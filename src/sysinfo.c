/*
 * sysinfo.c - reads the global /proc files and turns two CPU samples into
 * percentages and an elapsed-jiffies delta.
 *
 * <root>/stat is read exactly once per frame: the aggregate "cpu" line and
 * every "cpuN" line come from the same buffer.
 */
#define _GNU_SOURCE

#include "sysinfo.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

void sysinfo_state_init(sysinfo_state_t *st)
{
    memset(st, 0, sizeof *st);
}

void cpu_lines_init(cpu_lines_t *l)
{
    l->items = NULL;
    l->n = 0;
    l->cap = 0;
}

void cpu_lines_free(cpu_lines_t *l)
{
    free(l->items);
    cpu_lines_init(l);
}

unsigned long long cpu_total(const cpustat_t *c)
{
    return c->user + c->nice + c->system + c->idle +
           c->iowait + c->irq + c->softirq + c->steal;
}

static unsigned long long sub_ull(unsigned long long a, unsigned long long b)
{
    return a >= b ? a - b : 0;
}

void cpu_pct_from_delta(const cpustat_t *now, const cpustat_t *prev,
                        double pct[8])
{
    const unsigned long long vals[8] = {
        sub_ull(now->user, prev->user),
        sub_ull(now->nice, prev->nice),
        sub_ull(now->system, prev->system),
        sub_ull(now->idle + now->iowait, prev->idle + prev->iowait),
        sub_ull(now->iowait, prev->iowait),
        sub_ull(now->irq, prev->irq),
        sub_ull(now->softirq, prev->softirq),
        sub_ull(now->steal, prev->steal),
    };
    unsigned long long t = cpu_total(now), pt = cpu_total(prev);
    unsigned long long dt = t > pt ? t - pt : 0;
    int i;

    for (i = 0; i < 8; i++)
        pct[i] = 0.0;
    if (dt == 0)
        return;

    /* the eight fields are shown as percentages of the elapsed total */
    for (i = 0; i < 8; i++)
        pct[i] = 100.0 * (double)vals[i] / (double)dt;
}

/* Parse the eight numbers after "cpu" / "cpuN" (extra guest fields matter
 * no more than they do for the aggregate line, so they are ignored). */
static void parse_cpu_fields(const char *s, cpustat_t *c)
{
    unsigned long long v[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
    int n = 0;

    memset(c, 0, sizeof *c);
    for (;;) {
        unsigned long long x = 0;

        while (*s == ' ' || *s == '\t')
            s++;
        if (*s < '0' || *s > '9')
            break;
        while (*s >= '0' && *s <= '9') {
            x = x * 10 + (unsigned)(*s - '0');
            s++;
        }
        if (n < 8)
            v[n] = x;
        n++;
    }

    c->user = v[0];
    c->nice = v[1];
    c->system = v[2];
    c->idle = v[3];
    c->iowait = v[4];
    c->irq = v[5];
    c->softirq = v[6];
    c->steal = v[7];
}

static int cpu_lines_reserve(cpu_lines_t *l, int need)
{
    int cap;
    cpu_line_t *p;

    if (need <= l->cap)
        return 0;
    cap = l->cap ? l->cap : 16;
    while (cap < need) {
        if (cap > INT_MAX / 2)
            return -1;
        cap *= 2;
    }
    p = realloc(l->items, (size_t)cap * sizeof *p);
    if (!p)
        return -1;
    l->items = p;
    l->cap = cap;
    return 0;
}

/*
 * Walk a NUL-terminated stat buffer. The aggregate line is the first "cpu "
 * line; "cpuN" lines are appended to `lines` in file order. cpuN ids are not
 * assumed to be contiguous.
 */
static void parse_stat_buffer(char *buf, cpustat_t *agg, cpu_lines_t *lines)
{
    char *line = buf;
    int have_agg = 0;

    memset(agg, 0, sizeof *agg);
    if (lines)
        lines->n = 0;

    while (line && *line) {
        char *nl = strchr(line, '\n');

        if (nl)
            *nl = '\0';

        if (strncmp(line, "cpu", 3) == 0) {
            if ((line[3] == ' ' || line[3] == '\t') && !have_agg) {
                parse_cpu_fields(line + 3, agg);
                have_agg = 1;
            } else if (line[3] >= '0' && line[3] <= '9' && lines) {
                char *end = NULL;
                long id = strtol(line + 3, &end, 10);

                if (end != line + 3 && id >= 0 && id <= INT_MAX &&
                    cpu_lines_reserve(lines, lines->n + 1) == 0) {
                    cpu_line_t *out = &lines->items[lines->n++];

                    out->id = (int)id;
                    parse_cpu_fields(end, &out->st);
                }
            }
        }
        line = nl ? nl + 1 : NULL;
    }
}

void read_cpustat(cpustat_t *c)
{
    char buf[4096];
    char *nl;

    memset(c, 0, sizeof *c);
    if (slurp_at(proc_root_fd(), "stat", buf, sizeof buf) <= 0)
        return;

    nl = strchr(buf, '\n');
    if (nl)
        *nl = '\0';
    if (strncmp(buf, "cpu", 3) == 0)
        parse_cpu_fields(buf + 3, c);
}

void read_meminfo(meminfo_t *m)
{
    char buf[8192];
    char *line;
    int have_avail = 0;

    memset(m, 0, sizeof *m);
    if (slurp_at(proc_root_fd(), "meminfo", buf, sizeof buf) <= 0)
        return;

    for (line = strtok(buf, "\n"); line; line = strtok(NULL, "\n")) {
        unsigned long long v;

        if (sscanf(line, "MemTotal: %llu", &v) == 1)
            m->total = v;
        else if (sscanf(line, "MemFree: %llu", &v) == 1)
            m->free_ = v;
        else if (sscanf(line, "MemAvailable: %llu", &v) == 1) {
            m->avail = v;
            have_avail = 1;
        } else if (sscanf(line, "Buffers: %llu", &v) == 1)
            m->buffers = v;
        else if (sscanf(line, "Cached: %llu", &v) == 1)
            m->cached = v;
        else if (sscanf(line, "SReclaimable: %llu", &v) == 1)
            m->sreclaim = v;
        else if (sscanf(line, "SwapTotal: %llu", &v) == 1)
            m->swap_total = v;
        else if (sscanf(line, "SwapFree: %llu", &v) == 1)
            m->swap_free = v;
    }

    /*
     * MemAvailable appeared in Linux 3.14. On older kernels fall back to the
     * classic estimate instead of leaving zeroes (which would show all RAM as
     * used). Missing Buffers/Cached/SReclaimable simply contribute zero.
     */
    if (!have_avail && m->total > 0)
        m->avail = m->free_ + m->buffers + m->cached + m->sreclaim;
}

void read_load_uptime(double load[3], double *uptime)
{
    char buf[256];
    double up = 0;

    load[0] = load[1] = load[2] = 0.0;
    if (slurp_at(proc_root_fd(), "loadavg", buf, sizeof buf) > 0)
        sscanf(buf, "%lf %lf %lf", &load[0], &load[1], &load[2]);

    if (slurp_at(proc_root_fd(), "uptime", buf, sizeof buf) > 0)
        sscanf(buf, "%lf", &up);
    *uptime = up;
}

void sysinfo_refresh_lines(sysinfo_state_t *st, meminfo_t *m, double load[3],
                           double *uptime, double cpu_pct[8],
                           unsigned long long *delta_total,
                           cpu_lines_t *lines)
{
    /*
     * Static so a /proc/stat with many cores does not land on the stack.
     * One read covers the aggregate line and every cpuN line.
     */
    static char buf[65536];
    cpustat_t now;
    unsigned long long t, pt, dt;

    if (slurp_at(proc_root_fd(), "stat", buf, sizeof buf) > 0) {
        parse_stat_buffer(buf, &now, lines);
    } else {
        memset(&now, 0, sizeof now);
        if (lines)
            lines->n = 0;
    }

    if (!st->have_cpu_prev)
        memset(&st->cpu_prev, 0, sizeof st->cpu_prev);

    cpu_pct_from_delta(&now, &st->cpu_prev, cpu_pct);

    t = cpu_total(&now);
    pt = cpu_total(&st->cpu_prev);
    dt = t > pt ? t - pt : 0;

    read_meminfo(m);
    read_load_uptime(load, uptime);

    st->cpu_prev = now;
    st->have_cpu_prev = 1;

    *delta_total = dt;
}

void sysinfo_refresh(sysinfo_state_t *st, meminfo_t *m, double load[3],
                     double *uptime, double cpu_pct[8],
                     unsigned long long *delta_total)
{
    sysinfo_refresh_lines(st, m, load, uptime, cpu_pct, delta_total, NULL);
}
