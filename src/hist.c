/*
 * hist.c - ring buffer of the graph metrics (sysstats.h). A metric is
 * only allocated while some graph panel shows it, so a layout without graphs
 * pays nothing. hist_push() runs after sysstats_refresh() and skips a metric
 * whose source is unavailable or still on its first (rate = -1) sample, so a
 * graph never records a fake zero.
 */
#include "sysstats.h"

#include <stdlib.h>
#include <string.h>

#define NMETRICS ((int)(sizeof hist_names / sizeof hist_names[0]))

static const char *const hist_names[] = {
    "cpu", "mem", "swap", "load", "net.rx", "net.tx", "disk.rd", "disk.wr",
    "psi.cpu", "psi.mem", "psi.io", "temp", "gpu"
};
static const char *const hist_units[] = {
    "%", "%", "%", "", "B/s", "B/s", "B/s", "B/s", "%", "%", "%", "C", "%"
};

typedef struct {
    double *buf;        /* HIST_LEN samples, NULL while disabled */
    int head;           /* next slot to write                   */
    int count;          /* valid samples, <= HIST_LEN           */
    int refs;           /* panels showing this metric           */
} hist_t;

static hist_t g_hist[NMETRICS];

int hist_find(const char *name)
{
    int i;

    if (!name)
        return -1;
    for (i = 0; i < NMETRICS; i++)
        if (strcmp(hist_names[i], name) == 0)
            return i;
    return -1;
}

int hist_metrics(void)
{
    return NMETRICS;
}

const char *hist_name(int id)
{
    return id >= 0 && id < NMETRICS ? hist_names[id] : "";
}

const char *hist_unit(int id)
{
    return id >= 0 && id < NMETRICS ? hist_units[id] : "";
}

void hist_enable(int id)
{
    hist_t *h;

    if (id < 0 || id >= NMETRICS)
        return;
    h = &g_hist[id];
    if (h->refs == 0) {
        h->buf = calloc(HIST_LEN, sizeof *h->buf);
        h->head = 0;
        h->count = 0;
    }
    h->refs++;
}

void hist_disable(int id)
{
    hist_t *h;

    if (id < 0 || id >= NMETRICS)
        return;
    h = &g_hist[id];
    if (h->refs <= 0)
        return;
    h->refs--;
    if (h->refs == 0) {
        free(h->buf);
        h->buf = NULL;
        h->head = 0;
        h->count = 0;
    }
}

unsigned hist_needs(void)
{
    unsigned need = 0;

    if (g_hist[hist_find("net.rx")].refs > 0 ||
        g_hist[hist_find("net.tx")].refs > 0)
        need |= SYS_NEED_NET;
    if (g_hist[hist_find("disk.rd")].refs > 0 ||
        g_hist[hist_find("disk.wr")].refs > 0)
        need |= SYS_NEED_DISK;
    if (g_hist[hist_find("psi.cpu")].refs > 0 ||
        g_hist[hist_find("psi.mem")].refs > 0 ||
        g_hist[hist_find("psi.io")].refs > 0)
        need |= SYS_NEED_PSI;
    if (g_hist[hist_find("temp")].refs > 0)
        need |= SYS_NEED_TEMP;
    if (g_hist[hist_find("gpu")].refs > 0)
        need |= SYS_NEED_GPU;
    return need;
}

static void hist_append(int id, double v)
{
    hist_t *h = &g_hist[id];

    if (!h->buf)
        return;
    h->buf[h->head] = v;
    h->head = (h->head + 1) % HIST_LEN;
    if (h->count < HIST_LEN)
        h->count++;
}

/* Used / total for RAM, with the old-kernel fallback when MemAvailable is
 * missing (same formula as the mem panel). */
static double mem_used_pct(const meminfo_t *m)
{
    double used;

    if (m->total == 0)
        return 0.0;
    if (m->avail > 0 && m->avail <= m->total)
        used = (double)(m->total - m->avail);
    else
        used = (double)m->total - (double)m->free_ - (double)m->buffers -
               (double)m->cached - (double)m->sreclaim;
    if (used < 0.0)
        used = 0.0;
    return 100.0 * used / (double)m->total;
}

int hist_sample(const snapshot_t *s, const sysstats_t *ss, int id, double *value)
{
    double v = 0.0;
    int valid = 0;

    switch (id) {
    case 0: { /* cpu: total busy, 100 - idle - iowait */
        v = s->cpu_pct[0] + s->cpu_pct[1] + s->cpu_pct[2] + s->cpu_pct[5] +
            s->cpu_pct[6] + s->cpu_pct[7];
        if (v < 0.0)
            v = 0.0;
        else if (v > 100.0)
            v = 100.0;
        valid = 1;
        break;
    }
    case 1: /* mem */
        v = mem_used_pct(&s->mem);
        valid = s->mem.total > 0;
        break;
    case 2: /* swap: a machine without swap is a valid flat zero */
        v = s->mem.swap_total > 0
                ? 100.0 * (double)(s->mem.swap_total - s->mem.swap_free) /
                      (double)s->mem.swap_total
                : 0.0;
        valid = 1;
        break;
    case 3: /* load, 1 min */
        v = s->load[0];
        valid = 1;
        break;
    case 4: case 5: { /* net.rx / net.tx: every interface but lo */
        double sum = 0.0;
        int i, n = 0, ok = 1;

        for (i = 0; i < ss->nnets; i++) {
            const net_stat_t *n_ = &ss->nets[i];

            if (strcmp(n_->name, "lo") == 0)
                continue;
            n++;
            if (id == 4) {
                if (n_->rx_bps < 0.0)
                    ok = 0;
                else
                    sum += n_->rx_bps;
            } else {
                if (n_->tx_bps < 0.0)
                    ok = 0;
                else
                    sum += n_->tx_bps;
            }
        }
        v = sum;
        valid = ok && n > 0;
        break;
    }
    case 6: case 7: { /* disk.rd / disk.wr: all whole disks */
        double sum = 0.0;
        int i, ok = ss->ndisks > 0;

        for (i = 0; i < ss->ndisks; i++) {
            double r = id == 6 ? ss->disks[i].rd_bps : ss->disks[i].wr_bps;

            if (r < 0.0)
                ok = 0;
            else
                sum += r;
        }
        v = sum;
        valid = ok;
        break;
    }
    case 8: /* psi.cpu some avg10 */
        if (ss->psi_cpu.have) {
            v = ss->psi_cpu.some10;
            valid = 1;
        }
        break;
    case 9: /* psi.mem */
        if (ss->psi_mem.have) {
            v = ss->psi_mem.some10;
            valid = 1;
        }
        break;
    case 10: /* psi.io */
        if (ss->psi_io.have) {
            v = ss->psi_io.some10;
            valid = 1;
        }
        break;
    case 11: /* temp: hottest sensor */
        if (ss->ntemps > 0) {
            int i;

            v = ss->temps[0].celsius;
            for (i = 1; i < ss->ntemps; i++)
                if (ss->temps[i].celsius > v)
                    v = ss->temps[i].celsius;
            valid = 1;
        }
        break;
    case 12: { /* gpu: busiest GPU that exposes a busy figure */
        int i, found = 0;

        for (i = 0; i < ss->ngpus; i++) {
            if (ss->gpus[i].busy < 0.0)
                continue;
            if (!found || ss->gpus[i].busy > v) {
                v = ss->gpus[i].busy;
                found = 1;
            }
        }
        valid = found;
        break;
    }
    default:
        break;
    }

    *value = v;
    return valid;
}

void hist_push(const snapshot_t *s, const sysstats_t *ss)
{
    int i;

    if (!s || !ss)
        return;
    for (i = 0; i < NMETRICS; i++) {
        double value;
        if (g_hist[i].refs > 0 && hist_sample(s, ss, i, &value))
            hist_append(i, value);
    }
}

int hist_count(int id)
{
    if (id < 0 || id >= NMETRICS)
        return 0;
    return g_hist[id].count;
}

double hist_value(int id, int k)
{
    hist_t *h;

    if (id < 0 || id >= NMETRICS)
        return 0.0;
    h = &g_hist[id];
    if (!h->buf || k < 0 || k >= h->count)
        return 0.0;
    return h->buf[(h->head - h->count + k + HIST_LEN) % HIST_LEN];
}

void hist_free(void)
{
    int i;

    for (i = 0; i < NMETRICS; i++) {
        free(g_hist[i].buf);
        memset(&g_hist[i], 0, sizeof g_hist[i]);
    }
}
