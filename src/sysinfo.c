/*
 * sysinfo.c - reads the global /proc files and turns two CPU samples into
 * percentages and an elapsed-jiffies delta.
 */
#define _GNU_SOURCE

#include "sysinfo.h"

#include <stdio.h>
#include <string.h>

#include "util.h"

void sysinfo_state_init(sysinfo_state_t *st)
{
    memset(st, 0, sizeof *st);
}

unsigned long long cpu_total(const cpustat_t *c)
{
    return c->user + c->nice + c->system + c->idle +
           c->iowait + c->irq + c->softirq + c->steal;
}

void read_cpustat(cpustat_t *c)
{
    char path[MTOP_PATH_MAX], buf[4096];

    memset(c, 0, sizeof *c);
    if (proc_path(path, sizeof path, "stat") != 0)
        return;
    if (slurp(path, buf, sizeof buf) <= 0)
        return;

    /* first line: "cpu  user nice system idle iowait irq softirq steal ..." */
    sscanf(buf, "cpu %llu %llu %llu %llu %llu %llu %llu %llu",
           &c->user, &c->nice, &c->system, &c->idle,
           &c->iowait, &c->irq, &c->softirq, &c->steal);
}

void read_meminfo(meminfo_t *m)
{
    char path[MTOP_PATH_MAX], buf[8192];
    char *line;
    int have_avail = 0;

    memset(m, 0, sizeof *m);
    if (proc_path(path, sizeof path, "meminfo") != 0)
        return;
    if (slurp(path, buf, sizeof buf) <= 0)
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
    char path[MTOP_PATH_MAX], buf[256];
    double up = 0;

    load[0] = load[1] = load[2] = 0.0;
    if (proc_path(path, sizeof path, "loadavg") == 0 &&
        slurp(path, buf, sizeof buf) > 0)
        sscanf(buf, "%lf %lf %lf", &load[0], &load[1], &load[2]);

    if (proc_path(path, sizeof path, "uptime") == 0 &&
        slurp(path, buf, sizeof buf) > 0)
        sscanf(buf, "%lf", &up);
    *uptime = up;
}

static void compute_cpu_deltas(const cpustat_t *now, const cpustat_t *prev,
                               double pct[8])
{
    unsigned long long t, ti, pt, pti, dt, di;
    int i;

    for (i = 0; i < 8; i++)
        pct[i] = 0.0;

    t = cpu_total(now);
    ti = now->idle + now->iowait;
    pt = cpu_total(prev);
    pti = prev->idle + prev->iowait;

    dt = (t > pt) ? t - pt : 0;
    di = (ti > pti) ? ti - pti : 0;
    if (dt == 0)
        return;

    /* the eight fields are shown as percentages of the elapsed total */
    {
        const unsigned long long vals[8] = {
            now->user - prev->user,
            now->nice - prev->nice,
            now->system - prev->system,
            di,
            now->iowait - prev->iowait,
            now->irq - prev->irq,
            now->softirq - prev->softirq,
            now->steal - prev->steal,
        };
        for (i = 0; i < 8; i++)
            pct[i] = 100.0 * (double)vals[i] / (double)dt;
    }
}

void sysinfo_refresh(sysinfo_state_t *st, meminfo_t *m, double load[3],
                     double *uptime, double cpu_pct[8],
                     unsigned long long *delta_total)
{
    cpustat_t now;
    unsigned long long t, pt, dt;

    read_cpustat(&now);
    if (!st->have_cpu_prev)
        memset(&st->cpu_prev, 0, sizeof st->cpu_prev);

    compute_cpu_deltas(&now, &st->cpu_prev, cpu_pct);

    t = cpu_total(&now);
    pt = cpu_total(&st->cpu_prev);
    dt = (t > pt) ? t - pt : 0;

    read_meminfo(m);
    read_load_uptime(load, uptime);

    st->cpu_prev = now;
    st->have_cpu_prev = 1;

    *delta_total = dt;
}
