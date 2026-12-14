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
}

const char *const diagnosis_name[METRICS] = {
    "CPU busy", "RAM used", "GPU busy", "Disk busy", NULL, NULL,
    "CPU pressure", "Memory pressure", "I/O pressure"
};
/* Percentages in tenths. PSI some avg10 measures time with tasks waiting. */
const unsigned diagnosis_limit[METRICS] = {900, 900, 900, 900, 0, 0, 200, 100, 100};

static void sustained(frame_t *f, diagnosis_t *d)
{
    for (int i = 0; i < METRICS; i++) {
        uint64_t v = f->h.value[i];
        if (!diagnosis_limit[i] || v == UINT64_MAX || v < diagnosis_limit[i])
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
        if (samples < 3 || span < 10000)
            continue;
        finding_t *item = &d->items[d->count++];
        snprintf(item->text, sizeof item->text,
                 "%s %.1f%%  (>= %u%% for %llu%s s)%s", diagnosis_name[i], v / 10.,
                 diagnosis_limit[i] / 10, (unsigned long long)(span / 1000),
                 span >= 60000 ? "+" : "", i >= PSI_CPU ? "  PSI some avg10" : "");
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
        double base = 0;
        int j;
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
            now < base * 4 || prev < base * 4 || now < base + MIB || prev < base + MIB)
            continue;
        char rate[32], normal[32];
        fmt_rate(rate, sizeof rate, now);
        fmt_rate(normal, sizeof normal, base);
        finding_t *item = &d->items[d->count++];
        snprintf(item->text, sizeof item->text, "Network %s surge: %s/s  (baseline %s/s)",
                 i == RX ? "RX" : "TX", rate, normal);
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

/* Only current tasks large enough to have grown by 64 MiB can qualify.
 * Match (pid, starttime) even when the UI has reordered historical rows. */
static void growth(frame_t **points, diagnosis_t *d)
{
    frame_t *f = points[0];
    size_t n = 0;
    d->rss_ready = 1;
    for (size_t i = 0; i < f->h.count; i++)
        if (le64toh(f->rows[i].rss) >= 64 * MIB)
            n++;
    if (!n)
        return;
    trend_t *t = calloc(n, sizeof *t);
    if (!t) {
        d->incomplete = 1;
        return;
    }
    n = 0;
    for (size_t i = 0; i < f->h.count; i++) {
        uint64_t rss = le64toh(f->rows[i].rss);
        if (rss >= 64 * MIB && rss != UINT64_MAX)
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
                rss < match->rss && match->rss - rss >= MIB) {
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
        if (t[i].seen == POINTS - 1 && delta >= 64 * MIB &&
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
