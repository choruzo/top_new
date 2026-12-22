#define _DEFAULT_SOURCE
#include "diagnosis.h"
#include "format.h"

#include <endian.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MIB (1024ULL * 1024)
#define POINTS 5

/* Never infer continuity through a pause or across a long sampling gap. */
static int adjacent(const frame_t *f)
{
    return f->prev && f->h.elapsed_ms - f->prev->h.elapsed_ms <= 10000;
}

static void culprit(finding_t *item, const row_t *r, double usage)
{
    item->usage = usage;
    item->pid = le64toh(r->pid);
    item->start = le64toh(r->start);
    snprintf(item->name, sizeof item->name, "%s", r->name);
}

/* Evidence is from the selected sample. Disk I/O is per task across all
 * devices, so the top writer need not be using the busiest disk. */
static void leader(frame_t *f, int metric, finding_t *item)
{
    const row_t *best = NULL;
    double max = 0;
    char amount[32];
    for (size_t i = 0; i < f->h.count; i++) {
        const row_t *r = f->rows + i;
        uint64_t v = le64toh(metric == CPU ? r->cpu : metric == RAM ? r->rss : r->read);
        if (v == UINT64_MAX)
            continue;
        double value = (double)v;
        if (metric == DISK) {
            uint64_t write = le64toh(r->write);
            if (write == UINT64_MAX)
                continue;
            value += write;
        }
        if (value > max) {
            best = r;
            max = value;
        }
    }
    if (!best)
        return;
    if (metric == CPU)
        snprintf(amount, sizeof amount, "%.1f%% CPU", max / 10.);
    else if (metric == RAM)
        fmt_size(amount, sizeof amount, le64toh(best->rss));
    else
        fmt_rate(amount, sizeof amount, max);
    snprintf(item->detail, sizeof item->detail, "Top observed: %s (%llu)  %s%s",
             best->name, (unsigned long long)le64toh(best->pid), amount,
             metric == DISK ? "/s I/O across devices" : metric == RAM ? " RSS" : "");
    culprit(item, best, metric == CPU ? max / 10. : max);
}

const char *const diagnosis_name[METRICS] = {
    "CPU busy", "RAM used", "GPU busy", "Disk busy", NULL, NULL,
    "CPU pressure", "Memory pressure", "I/O pressure"
};

static const char *const names[DIAG_SETTINGS] = {
    "cpu", "ram", "gpu", "disk", "net_rx", "net_tx",
    "psi_cpu", "psi_mem", "psi_io", "rss_growth", "seconds"
};
/* Percentages in tenths. PSI some avg10 measures time with tasks waiting. */
unsigned long long diagnosis_limit[DIAG_SETTINGS] = {
    900, 900, 900, 900, MIB, MIB, 200, 100, 100, 64 * MIB, 10
};

int diagnosis_set(const char *name, const char *value, char *err, size_t cap)
{
    int i = 0, bytes;
    char *end;
    double v, scale = 1;

    while (i < DIAG_SETTINGS && strcmp(name, names[i]))
        i++;
    if (i == DIAG_SETTINGS) {
        snprintf(err, cap, "unknown alert '%s' (expected cpu, ram, gpu, disk, psi_cpu, "
                 "psi_mem, psi_io, net_rx, net_tx, rss_growth or seconds)", name);
        return -1;
    }
    if (i != DIAG_SECONDS && !strcmp(value, "off")) {
        diagnosis_limit[i] = 0;
        return 0;
    }
    bytes = i == RX || i == TX || i == DIAG_RSS_GROWTH;
    v = strtod(value, &end);
    if (end != value && bytes && *end) {
        scale = *end == 'K' ? 1024. : *end == 'M' ? 1024. * 1024 :
                *end == 'G' ? 1024. * 1024 * 1024 : 0;
        end++;
    } else if (end != value && !bytes && *end == (i == DIAG_SECONDS ? 's' : '%'))
        end++;
    /* written so that NaN fails too */
    if (end == value || *end ||
        !(bytes ? v * scale >= 1024 && v * scale <= 1e15 :
          i == DIAG_SECONDS ? v >= 5 && v <= 60 : v >= 1 && v <= 100)) {
        snprintf(err, cap, "bad value for alert.%s: '%s' (expected %s)", name, value,
                 bytes ? "bytes from 1K, with K, M or G, or off" :
                 i == DIAG_SECONDS ? "5 to 60 seconds" : "1 to 100 percent, or off");
        return -1;
    }
    diagnosis_limit[i] = (unsigned long long)(v * (bytes ? scale : i == DIAG_SECONDS ? 1 : 10) + .5);
    return 0;
}

static void sustained(frame_t *f, diagnosis_t *d)
{
    for (int i = 0; i < METRICS; i++) {
        uint64_t v = f->h.value[i];
        if (!diagnosis_name[i] || !diagnosis_limit[i] || v == UINT64_MAX || v < diagnosis_limit[i])
            continue;
        frame_t *p = f;
        int samples = 1;
        while (adjacent(p) && f->h.elapsed_ms - p->h.elapsed_ms < 60000) {
            uint64_t prev = p->prev->h.value[i];
            if (prev == UINT64_MAX || prev < diagnosis_limit[i])
                break;
            p = p->prev;
            samples++;
        }
        uint64_t span = f->h.elapsed_ms - p->h.elapsed_ms;
        if (samples < 3 || span < diagnosis_limit[DIAG_SECONDS] * 1000)
            continue;
        finding_t *item = &d->items[d->count++];
        snprintf(item->text, sizeof item->text,
                 "%s %.1f%%  (>= %g%% for %llu%s s)%s", diagnosis_name[i], v / 10.,
                 diagnosis_limit[i] / 10., (unsigned long long)(span / 1000),
                 span >= 60000 ? "+" : "", i >= PSI_CPU ? "  PSI some avg10" : "");
        item->rule = names[i];
        item->unit = "percent";
        item->metric = i;
        item->value = v / 10.;
        item->limit = diagnosis_limit[i] / 10.;
        item->seconds = (unsigned)(span / 1000);
        if (i == CPU || i == RAM || i == DISK)
            leader(f, i, item);
        else {
            const char *hint = i == GPU ? "Check the GPU panel for busy graphics clients." :
                               i == PSI_CPU ? "Tasks are waiting for CPU time. Check runnable tasks." :
                               i == PSI_MEM ? "Tasks are stalled on memory. Check swap and RSS growth." :
                               "Tasks are waiting for I/O. Compare disk and task rates.";
            snprintf(item->detail, sizeof item->detail, "%s", hint);
        }
    }
}

/* Compare two consecutive rates with the mean at four earlier checkpoints.
 * A relative increase alone is too noisy on nearly idle interfaces. */
static void traffic(frame_t **points, diagnosis_t *d)
{
    /* At a ten-second cadence the first checkpoint is itself a test
     * sample. Shift only the network baseline back one checkpoint. */
    frame_t *older[POINTS];
    if (points[0]->prev == points[1]) {
        frame_t *p = points[POINTS - 1];
        while (points[0]->h.elapsed_ms - p->h.elapsed_ms < POINTS * 10000) {
            if (!adjacent(p))
                return;
            p = p->prev;
        }
        older[0] = points[0];
        for (int j = 1; j < POINTS - 1; j++)
            older[j] = points[j + 1];
        older[POINTS - 1] = p;
        points = older;
    }
    for (int i = RX; i <= TX; i++) {
        double base = 0, limit = diagnosis_limit[i];
        int j;
        if (!diagnosis_limit[i])
            continue;
        for (j = 1; j < POINTS; j++) {
            uint64_t v = points[j]->h.value[i];
            if (v == UINT64_MAX)
                break;
            base += (double)v / (POINTS - 1);
        }
        if (j != POINTS)
            continue;
        frame_t *f = points[0];
        uint64_t now = f->h.value[i], prev = f->prev->h.value[i];
        if (now == UINT64_MAX || prev == UINT64_MAX ||
            now < base * 4 || prev < base * 4 || now < base + limit || prev < base + limit)
            continue;
        char rate[32], normal[32];
        fmt_rate(rate, sizeof rate, now);
        fmt_rate(normal, sizeof normal, base);
        finding_t *item = &d->items[d->count++];
        snprintf(item->text, sizeof item->text, "Network %s surge: %s/s  (baseline %s/s)",
                 i == RX ? "RX" : "TX", rate, normal);
        item->rule = names[i];
        item->unit = "bytes_per_second";
        item->metric = i;
        item->value = (double)now;
        item->limit = base * 4 > base + limit ? base * 4 : base + limit;
        item->seconds = (unsigned)((f->h.elapsed_ms - f->prev->h.elapsed_ms) / 1000);
    }
}

typedef struct {
    const row_t *row;
    uint64_t rss;
    int seen;
} trend_t;

static int by_pid(const void *a, const void *b)
{
    const trend_t *x = a, *y = b;
    return (x->row->pid > y->row->pid) - (x->row->pid < y->row->pid);
}

/* Only current tasks at least as large as the growth limit can qualify.
 * Match (pid, starttime) even when the UI has reordered historical rows. */
static void growth(frame_t **points, diagnosis_t *d)
{
    frame_t *f = points[0];
    size_t n = 0;
    uint64_t limit = diagnosis_limit[DIAG_RSS_GROWTH];
    d->rss_ready = 1;
    if (!limit)
        return;
    for (size_t i = 0; i < f->h.count; i++)
        if (le64toh(f->rows[i].rss) >= limit)
            n++;
    if (!n)
        return;
    /* every interval must grow; 1 MiB, less only for a tiny limit */
    uint64_t step = limit / 4 < MIB ? limit / 4 : MIB;
    trend_t *t = calloc(n, sizeof *t);
    if (!t) {
        d->incomplete = 1;
        return;
    }
    n = 0;
    for (size_t i = 0; i < f->h.count; i++) {
        uint64_t rss = le64toh(f->rows[i].rss);
        if (rss >= limit && rss != UINT64_MAX)
            t[n++] = (trend_t){f->rows + i, rss, 0};
    }
    qsort(t, n, sizeof *t, by_pid);
    for (int j = 1; j < POINTS; j++) {
        frame_t *old = points[j];
        if (timeline_load_rows(old)) {
            d->incomplete = 1;
            free(t);
            return;
        }
        for (size_t i = 0; i < old->h.count; i++) {
            const row_t *r = old->rows + i;
            trend_t key = {.row = r};
            trend_t *match = bsearch(&key, t, n, sizeof *t, by_pid);
            uint64_t rss = le64toh(r->rss);
            if (match && match->row->start == r->start && match->seen == j - 1 &&
                rss < match->rss && match->rss - rss >= step) {
                match->rss = rss;
                match->seen++;
            }
        }
        timeline_release_rows(old);
    }
    uint64_t largest = 0;
    const row_t *best = NULL;
    for (size_t i = 0; i < n; i++) {
        uint64_t delta = le64toh(t[i].row->rss) - t[i].rss;
        if (t[i].seen == POINTS - 1 && delta >= limit &&
            delta >= t[i].rss / 4 && delta > largest) {
            largest = delta;
            best = t[i].row;
        }
    }
    free(t);
    if (best) {
        char size[32];
        fmt_size(size, sizeof size, largest);
        finding_t *item = &d->items[d->count++];
        snprintf(item->text, sizeof item->text, "Steady RSS growth: %s (%llu)  +%s in %u s",
                 best->name, (unsigned long long)le64toh(best->pid), size, d->seconds);
        snprintf(item->detail, sizeof item->detail,
                 "Possible leak or cache growth. Check whether RSS levels off.");
        item->rule = names[DIAG_RSS_GROWTH];
        item->unit = "bytes";
        item->metric = DIAG_RSS_GROWTH;
        item->value = (double)largest;
        item->limit = (double)limit;
        item->seconds = d->seconds;
        culprit(item, best, (double)le64toh(best->rss));
    }
}

void diagnose(frame_t *f, diagnosis_t *d)
{
    frame_t *points[POINTS] = {f}, *p = f;
    *d = (diagnosis_t){0};
    if (timeline_load_rows(f)) {
        d->incomplete = 1;
        return;
    }
    sustained(f, d);
    int n = 1;
    while (n < POINTS && adjacent(p)) {
        p = p->prev;
        uint64_t age = f->h.elapsed_ms - p->h.elapsed_ms;
        d->seconds = (unsigned)(age / 1000);
        if (age >= (unsigned)n * 10000)
            points[n++] = p;
    }
    if (n == POINTS) {
        traffic(points, d);
        growth(points, d);
    }
}
