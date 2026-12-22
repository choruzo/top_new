/*
 * compare.c - compare two recordings (A baseline, B later capture).
 * timeline.c holds one recording at a time in static state, so each file is
 * read in turn: system metrics become mean/p95/max over known samples and
 * process rows are grouped by name (PIDs change between runs).
 *
 * Row order is: read one frame's rows, fold them into the per-process table,
 * then release the rows before moving to the next frame, so memory stays
 * bounded by the largest single frame plus the process names seen.
 */
#define _GNU_SOURCE

#include "compare.h"

#include "format.h"
#include "output.h"
#include "timeline.h"
#include "timeline_internal.h"

#include <endian.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- string-keyed hash map ------------------------------------------- */

typedef struct map_item {
    char name[32];
    void *value;
} map_item_t;

typedef struct {
    map_item_t **slots;
    size_t cap, len;
} map_t;

static uint64_t hash_name(const char *s)
{
    const unsigned char *p = (const unsigned char *)s;
    uint64_t h = 1469598103934665603ULL;

    while (*p) {
        h ^= *p++;
        h *= 1099511628211ULL;
    }
    return h;
}

static int map_init(map_t *m)
{
    m->cap = 64;
    m->len = 0;
    m->slots = calloc(m->cap, sizeof *m->slots);
    return m->slots ? 0 : -1;
}

static int map_grow(map_t *m)
{
    size_t cap = m->cap * 2;
    map_item_t **slots = calloc(cap, sizeof *slots);

    if (!slots)
        return -1;
    for (size_t i = 0; i < m->cap; i++) {
        map_item_t *it = m->slots[i];
        size_t j;

        if (!it)
            continue;
        j = (size_t)(hash_name(it->name) & (cap - 1));
        while (slots[j])
            j = (j + 1) & (cap - 1);
        slots[j] = it;
    }
    free(m->slots);
    m->slots = slots;
    m->cap = cap;
    return 0;
}

static void *map_get(const map_t *m, const char *name)
{
    size_t mask = m->cap - 1;
    size_t i = (size_t)(hash_name(name) & mask);

    while (m->slots[i]) {
        if (strcmp(m->slots[i]->name, name) == 0)
            return m->slots[i]->value;
        i = (i + 1) & mask;
    }
    return NULL;
}

/* Insert a new key. Callers check map_get() first. */
static int map_put(map_t *m, const char *name, void *value)
{
    size_t mask, i;

    if ((m->len + 1) * 10 >= m->cap * 7 && map_grow(m))
        return -1;
    mask = m->cap - 1;
    i = (size_t)(hash_name(name) & mask);
    while (m->slots[i])
        i = (i + 1) & mask;
    map_item_t *it = malloc(sizeof *it);
    if (!it)
        return -1;
    snprintf(it->name, sizeof it->name, "%.31s", name);
    it->value = value;
    m->slots[i] = it;
    m->len++;
    return 0;
}

static void map_destroy(map_t *m)
{
    if (m->slots) {
        for (size_t i = 0; i < m->cap; i++) {
            if (m->slots[i]) {
                free(m->slots[i]->value);
                free(m->slots[i]);
            }
        }
        free(m->slots);
    }
    memset(m, 0, sizeof *m);
}

static uint64_t add_u64(uint64_t a, uint64_t b)
{
    /* UINT64_MAX marks unknown in the file, so never produce it by sum. */
    if (UINT64_MAX - a < b)
        return UINT64_MAX - 1;
    return a + b;
}

/* ---- readings and summaries ------------------------------------------ */

static int is_percent(int metric)
{
    return metric <= DISK || metric >= PSI_CPU;
}

static const char *const metric_labels[METRICS] = {
    "CPU", "RAM", "GPU", "DISK", "RX", "TX", "PSI CPU", "PSI MEM", "PSI IO"
};

static const char *const metric_json[METRICS] = {
    "cpu", "ram", "gpu", "disk", "rx", "tx", "psi_cpu", "psi_mem", "psi_io"
};

typedef struct {
    size_t known, cap;
    uint64_t *values;
    double mean;        /* raw units: tenths of %, or bytes/s */
    uint64_t p95, max;  /* raw units */
} metric_t;

typedef struct {
    char name[32];
    double cpu_mean;    /* % */
    int rss_known;
    uint64_t rss_max;   /* bytes */
    int io_known;
    double io_mean;     /* bytes/s */
} proc_stat_t;

typedef struct {
    char name[32];
    proc_stat_t st;
} named_proc_t;

typedef struct {
    metric_t metrics[METRICS];
    size_t frames;
    uint64_t duration_ms;
    named_proc_t *procs;
    size_t nprocs;
} recording_t;

/* Per-frame accumulation, summed by process name. */
typedef struct {
    char name[32];
    uint64_t cpu;       /* tenths, summed over rows of this name */
    uint64_t rss;
    int rss_known;
    double io;
    int io_known;
} frame_acc_t;

/* Per-recording process accumulation. */
typedef struct {
    double cpu_sum;     /* tenths summed over all frames */
    uint64_t rss_max;
    int rss_known;
    double io_sum;
    int io_known;
    size_t io_unknown;  /* frames where it was there but had no rate */
} file_acc_t;

typedef struct {
    char name[32];
    int has_a, has_b;
    proc_stat_t a, b;
} proc_row_t;

static int cmp_u64(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a;
    uint64_t y = *(const uint64_t *)b;

    return (x > y) - (x < y);
}

static int metric_add(metric_t *m, uint64_t v)
{
    if (m->known == m->cap) {
        size_t cap = m->cap ? m->cap * 2 : 64;
        uint64_t *values = realloc(m->values, cap * sizeof *values);

        if (!values)
            return -1;
        m->values = values;
        m->cap = cap;
    }
    m->values[m->known++] = v;
    return 0;
}

static void metric_finish(metric_t *m)
{
    double sum = 0.0;

    if (!m->known)
        return;
    qsort(m->values, m->known, sizeof *m->values, cmp_u64);
    for (size_t i = 0; i < m->known; i++)
        sum += (double)m->values[i];
    m->mean = sum / (double)m->known;
    m->max = m->values[m->known - 1];
    /* nearest rank: ceil(0.95 * n), 1-based, clamped to the samples */
    size_t rank = (m->known * 95 + 99) / 100;
    if (rank == 0)
        rank = 1;
    if (rank > m->known)
        rank = m->known;
    m->p95 = m->values[rank - 1];
}

static void recording_free(recording_t *r)
{
    for (int i = 0; i < METRICS; i++) {
        free(r->metrics[i].values);
        r->metrics[i].values = NULL;
    }
    free(r->procs);
    r->procs = NULL;
    r->nprocs = 0;
}

/* Fold one frame's rows into its per-name map. */
static int add_frame_rows(map_t *fm, const frame_t *f)
{
    for (size_t i = 0; i < f->h.count; i++) {
        const row_t *row = f->rows + i;
        char name[32];
        frame_acc_t *e;
        uint64_t v;

        memcpy(name, row->name, sizeof name);
        name[sizeof name - 1] = 0;
        e = map_get(fm, name);
        if (!e) {
            e = calloc(1, sizeof *e);
            if (!e)
                return -1;
            snprintf(e->name, sizeof e->name, "%s", name);
            if (map_put(fm, e->name, e)) {
                free(e);
                return -1;
            }
        }
        v = le64toh(row->cpu);
        if (v != UINT64_MAX)
            e->cpu = add_u64(e->cpu, v);
        v = le64toh(row->rss);
        if (v != UINT64_MAX) {
            e->rss_known = 1;
            e->rss = add_u64(e->rss, v);
        }
        v = le64toh(row->read);
        if (v != UINT64_MAX) {
            e->io_known = 1;
            e->io += (double)v;
        }
        v = le64toh(row->write);
        if (v != UINT64_MAX) {
            e->io_known = 1;
            e->io += (double)v;
        }
    }
    return 0;
}

static int read_recording(const char *path, recording_t *out)
{
    map_t file_map = {0};
    frame_t *first;
    uint64_t start_ms = 0, end_ms = 0;
    int failed = 0, had_frames;

    memset(out, 0, sizeof *out);
    if (timeline_init(0, NULL, path) != 0)
        return -1;
    first = timeline_first();
    had_frames = first != NULL;
    if (!had_frames || map_init(&file_map))
        failed = 1;

    for (frame_t *f = first; f && !failed; f = f->next) {
        map_t fm = {0};

        out->frames++;
        if (out->frames == 1)
            start_ms = f->h.elapsed_ms;
        end_ms = f->h.elapsed_ms;
        for (int i = 0; i < METRICS; i++) {
            uint64_t v = f->h.value[i];

            if (v != UINT64_MAX && metric_add(&out->metrics[i], v)) {
                failed = 1;
                break;
            }
        }
        if (failed)
            break;
        if (timeline_load_rows(f)) {
            failed = 1;
            break;
        }
        if (map_init(&fm)) {
            timeline_release_rows(f);
            failed = 1;
            break;
        }
        if (add_frame_rows(&fm, f))
            failed = 1;
        timeline_release_rows(f);
        if (!failed) {
            for (size_t s = 0; s < fm.cap && !failed; s++) {
                frame_acc_t *fa = fm.slots[s] ? fm.slots[s]->value : NULL;
                file_acc_t *ga;

                if (!fa)
                    continue;
                ga = map_get(&file_map, fa->name);
                if (!ga) {
                    ga = calloc(1, sizeof *ga);
                    if (!ga || map_put(&file_map, fa->name, ga)) {
                        free(ga);
                        failed = 1;
                        break;
                    }
                }
                ga->cpu_sum += (double)fa->cpu;
                if (fa->rss_known) {
                    if (!ga->rss_known || fa->rss > ga->rss_max)
                        ga->rss_max = fa->rss;
                    ga->rss_known = 1;
                }
                if (fa->io_known) {
                    ga->io_known = 1;
                    ga->io_sum += fa->io;
                } else {
                    ga->io_unknown++;
                }
            }
        }
        map_destroy(&fm);
    }
    if (timeline_free())
        failed = 1;
    if (failed) {
        map_destroy(&file_map);
        recording_free(out);
        if (had_frames)
            fprintf(stderr, "mtop: --compare: cannot read recording data: %s\n",
                    path);
        return -1;
    }

    out->duration_ms = end_ms - start_ms;
    for (int i = 0; i < METRICS; i++) {
        metric_finish(&out->metrics[i]);
        /* Only the summary is needed while the other file is read. */
        free(out->metrics[i].values);
        out->metrics[i].values = NULL;
        out->metrics[i].cap = 0;
    }

    out->nprocs = file_map.len;
    out->procs = calloc(out->nprocs ? out->nprocs : 1, sizeof *out->procs);
    if (!out->procs) {
        map_destroy(&file_map);
        recording_free(out);
        fprintf(stderr, "mtop: --compare: out of memory\n");
        return -1;
    }
    {
        size_t k = 0;

        for (size_t s = 0; s < file_map.cap; s++) {
            map_item_t *it = file_map.slots[s];
            file_acc_t *ga;
            proc_stat_t *st;

            if (!it)
                continue;
            ga = it->value;
            st = &out->procs[k].st;
            snprintf(out->procs[k].name, sizeof out->procs[k].name, "%s",
                     it->name);
            /*
             * Thread recordings can repeat the same RSS in every thread row
             * of a process, and row_t has no tid/tgid marker to tell them
             * apart; grouping by name therefore sums those repeated values.
             */
            st->cpu_mean = ga->cpu_sum / (double)out->frames / 10.0;
            if (ga->rss_known) {
                st->rss_known = 1;
                st->rss_max = ga->rss_max;
            }
            if (ga->io_known) {
                st->io_known = 1;
                /* absent counts as 0, unknown (a first sample) does not */
                st->io_mean = ga->io_sum / (double)(out->frames - ga->io_unknown);
            }
            k++;
        }
    }
    map_destroy(&file_map);
    return 0;
}

/* ---- formatting helpers ---------------------------------------------- */

/* mtop never calls setlocale(), so printf keeps the C numeric locale. */

static void safe_copy(char *dst, size_t n, const char *src)
{
    size_t j = 0;

    if (!n)
        return;
    for (size_t i = 0; src[i] && j + 1 < n; i++) {
        unsigned char c = (unsigned char)src[i];

        dst[j++] = (c >= 32 && c < 127) ? (char)c : '?';
    }
    dst[j] = 0;
}

static void print_safe(const char *s)
{
    for (const unsigned char *p = (const unsigned char *)s; *p; p++)
        putchar(*p >= 32 && *p < 127 ? *p : '?');
}

static void fmt_stat(char *b, size_t n, int metric, int known, double raw)
{
    if (!known) {
        snprintf(b, n, "-");
    } else if (is_percent(metric)) {
        snprintf(b, n, "%.1f", raw / 10.0);
    } else {
        fmt_rate(b, n, raw);
    }
}

static void fmt_change(char *out, size_t n, int metric, const metric_t *a,
                       const metric_t *b)
{
    if (!a->known || !b->known) {
        snprintf(out, n, "-");
    } else if (is_percent(metric)) {
        double d = (b->mean - a->mean) / 10.0;

        if (d > -0.05 && d < 0.05)
            d = 0.0;
        snprintf(out, n, "%+.1f pp", d);
    } else if (a->mean == 0.0) {
        if (b->mean > 0.0)
            snprintf(out, n, "new");
        else
            snprintf(out, n, "+0%%");
    } else {
        double pct = (b->mean - a->mean) / a->mean * 100.0;

        if (pct > -0.5 && pct < 0.5)
            pct = 0.0;
        snprintf(out, n, "%+.0f%%", pct);
    }
}

static double abs_double(double v)
{
    return v < 0 ? -v : v;
}

static double cpu_change(const proc_row_t *r)
{
    double a = r->has_a ? r->a.cpu_mean : 0.0;
    double b = r->has_b ? r->b.cpu_mean : 0.0;

    return abs_double(b - a);
}

static double rss_change(const proc_row_t *r)
{
    int ha = r->has_a && r->a.rss_known;
    int hb = r->has_b && r->b.rss_known;
    uint64_t a, b;

    if (!ha && !hb)
        return -1.0;
    a = ha ? r->a.rss_max : 0;
    b = hb ? r->b.rss_max : 0;
    return a > b ? (double)(a - b) : (double)(b - a);
}

static int cmp_cpu_change(const void *x, const void *y)
{
    const proc_row_t *rx = *(const proc_row_t *const *)x;
    const proc_row_t *ry = *(const proc_row_t *const *)y;
    double dx = cpu_change(rx), dy = cpu_change(ry);

    if (dx != dy)
        return dx < dy ? 1 : -1;
    return strcmp(rx->name, ry->name);
}

static int cmp_rss_change(const void *x, const void *y)
{
    const proc_row_t *rx = *(const proc_row_t *const *)x;
    const proc_row_t *ry = *(const proc_row_t *const *)y;
    double dx = rss_change(rx), dy = rss_change(ry);

    if (dx != dy)
        return dx < dy ? 1 : -1;
    return strcmp(rx->name, ry->name);
}

static void fmt_rss_side(char *b, size_t n, int has, const proc_stat_t *st)
{
    if (!has || !st->rss_known)
        snprintf(b, n, "-");
    else
        fmt_size(b, n, (unsigned long long)st->rss_max);
}

static void fmt_rss_delta(char *b, size_t n, const proc_row_t *r)
{
    uint64_t a, bmax, diff;
    char sz[16];
    char sign;

    if (!r->has_a || !r->has_b || !r->a.rss_known || !r->b.rss_known) {
        snprintf(b, n, "-");
        return;
    }
    a = r->a.rss_max;
    bmax = r->b.rss_max;
    if (a == bmax) {
        fmt_size(b, n, 0);
        return;
    }
    if (bmax > a) {
        diff = bmax - a;
        sign = '+';
    } else {
        diff = a - bmax;
        sign = '-';
    }
    fmt_size(sz, sizeof sz, (unsigned long long)diff);
    snprintf(b, n, "%c%s", sign, sz);
}

static const char *presence_note(const proc_row_t *r)
{
    if (r->has_a && !r->has_b)
        return "gone";
    if (!r->has_a && r->has_b)
        return "new";
    return "";
}

/* ---- output ----------------------------------------------------------- */

static void print_text(const char *a, const char *b, const recording_t *ra,
                       const recording_t *rb, proc_row_t **by_cpu,
                       proc_row_t **by_rss, size_t nrows)
{
    char buf[32], change[64], cell[32];

    fputs("Baseline A: ", stdout);
    print_safe(a);
    printf("  %zu samples  %.1fs\n", ra->frames, ra->duration_ms / 1000.0);
    fputs("Compare  B: ", stdout);
    print_safe(b);
    printf("  %zu samples  %.1fs\n\n", rb->frames, rb->duration_ms / 1000.0);

    printf("%-10s %8s %8s %10s %8s %8s %8s %8s\n",
           "METRIC", "A mean", "B mean", "CHANGE", "A p95", "B p95",
           "A max", "B max");
    for (int i = 0; i < METRICS; i++) {
        const metric_t *ma = &ra->metrics[i];
        const metric_t *mb = &rb->metrics[i];

        fmt_change(change, sizeof change, i, ma, mb);
        printf("%-10s ", metric_labels[i]);
        fmt_stat(cell, sizeof cell, i, ma->known, ma->mean);
        printf("%8s ", cell);
        fmt_stat(cell, sizeof cell, i, mb->known, mb->mean);
        printf("%8s ", cell);
        printf("%10s ", change);
        fmt_stat(cell, sizeof cell, i, ma->known, (double)ma->p95);
        printf("%8s ", cell);
        fmt_stat(cell, sizeof cell, i, mb->known, (double)mb->p95);
        printf("%8s ", cell);
        fmt_stat(cell, sizeof cell, i, ma->known, (double)ma->max);
        printf("%8s ", cell);
        fmt_stat(cell, sizeof cell, i, mb->known, (double)mb->max);
        printf("%8s\n", cell);
    }

    printf("\nProcesses with largest CPU mean change\n");
    printf("%-31s %8s %8s %10s  %s\n", "PROCESS", "A CPU%", "B CPU%",
           "CHANGE", "NOTE");
    {
        int shown = 0;

        for (size_t i = 0; i < nrows && shown < 10; i++) {
            proc_row_t *r = by_cpu[i];

            if (cpu_change(r) == 0.0 && r->has_a == r->has_b)
                continue;
            safe_copy(buf, sizeof buf, r->name);
            printf("%-31s ", buf);
            if (r->has_a)
                printf("%8.1f ", r->a.cpu_mean);
            else
                printf("%8s ", "-");
            if (r->has_b)
                printf("%8.1f ", r->b.cpu_mean);
            else
                printf("%8s ", "-");
            if (r->has_a && r->has_b) {
                double d = r->b.cpu_mean - r->a.cpu_mean;

                if (d > -0.05 && d < 0.05)
                    d = 0.0;
                snprintf(change, sizeof change, "%+.1f pp", d);
            } else {
                snprintf(change, sizeof change, "-");
            }
            printf("%10s  %s\n", change, presence_note(r));
            shown++;
        }
        if (!shown)
            puts("(none)");
    }

    printf("\nProcesses with largest max RSS change\n");
    printf("%-31s %8s %8s %10s  %s\n", "PROCESS", "A RSS", "B RSS",
           "CHANGE", "NOTE");
    {
        int shown = 0;

        for (size_t i = 0; i < nrows && shown < 10; i++) {
            proc_row_t *r = by_rss[i];
            double delta = rss_change(r);

            if (delta <= 0.0 && r->has_a == r->has_b)
                continue;
            safe_copy(buf, sizeof buf, r->name);
            printf("%-31s ", buf);
            fmt_rss_side(cell, sizeof cell, r->has_a, &r->a);
            printf("%8s ", cell);
            fmt_rss_side(cell, sizeof cell, r->has_b, &r->b);
            printf("%8s ", cell);
            fmt_rss_delta(change, sizeof change, r);
            printf("%10s  %s\n", change, presence_note(r));
            shown++;
        }
        if (!shown)
            puts("(none)");
    }
}

static void json_metric_number(FILE *f, int metric, double raw)
{
    double v = is_percent(metric) ? raw / 10.0 : raw;

    fprintf(f, "%.1f", v);
}

static void json_metric_side(FILE *f, int metric, const metric_t *m)
{
    if (!m->known) {
        fputs("null", f);
        return;
    }
    fputs("{\"mean\":", f);
    json_metric_number(f, metric, m->mean);
    fputs(",\"p95\":", f);
    json_metric_number(f, metric, (double)m->p95);
    fputs(",\"max\":", f);
    json_metric_number(f, metric, (double)m->max);
    fputc('}', f);
}

static void json_proc_side(FILE *f, int has, const proc_stat_t *st)
{
    if (!has) {
        fputs("null", f);
        return;
    }
    fprintf(f, "{\"cpu_mean\":%.1f,\"rss_max\":", st->cpu_mean);
    if (st->rss_known)
        fprintf(f, "%llu", (unsigned long long)st->rss_max);
    else
        fputs("null", f);
    fputs(",\"io_mean\":", f);
    if (st->io_known)
        fprintf(f, "%.1f", st->io_mean);
    else
        fputs("null", f);
    fputc('}', f);
}

static void print_json(const char *a, const char *b, const recording_t *ra,
                       const recording_t *rb, proc_row_t **by_cpu,
                       size_t nrows)
{
    fputs("{\"a\":{\"file\":", stdout);
    output_json_string(stdout, a);
    printf(",\"samples\":%zu,\"duration_s\":%.3f},\"b\":{\"file\":",
           ra->frames, ra->duration_ms / 1000.0);
    output_json_string(stdout, b);
    printf(",\"samples\":%zu,\"duration_s\":%.3f},\"metrics\":{",
           rb->frames, rb->duration_ms / 1000.0);
    for (int i = 0; i < METRICS; i++) {
        if (i)
            fputc(',', stdout);
        fprintf(stdout, "\"%s\":{\"unit\":\"%s\",\"a\":",
                metric_json[i], is_percent(i) ? "percent" : "bytes/s");
        json_metric_side(stdout, i, &ra->metrics[i]);
        fputs(",\"b\":", stdout);
        json_metric_side(stdout, i, &rb->metrics[i]);
        fputc('}', stdout);
    }
    fputs("},\"processes\":[", stdout);
    for (size_t i = 0; i < nrows; i++) {
        proc_row_t *r = by_cpu[i];

        if (i)
            fputc(',', stdout);
        fputs("{\"name\":", stdout);
        output_json_string(stdout, r->name);
        fputs(",\"a\":", stdout);
        json_proc_side(stdout, r->has_a, &r->a);
        fputs(",\"b\":", stdout);
        json_proc_side(stdout, r->has_b, &r->b);
        fputc('}', stdout);
    }
    fputs("]}\n", stdout);
}

/* ---- entry point ------------------------------------------------------ */

int compare_recordings(const char *a, const char *b, int json)
{
    recording_t ra = {0}, rb = {0};
    map_t combined = {0};
    proc_row_t **by_cpu = NULL, **by_rss = NULL;
    size_t nrows = 0, k;
    int rc = 2;

    if (read_recording(a, &ra))
        goto done;
    if (read_recording(b, &rb))
        goto done;
    if (map_init(&combined)) {
        fprintf(stderr, "mtop: --compare: out of memory\n");
        goto done;
    }
    for (size_t i = 0; i < ra.nprocs; i++) {
        proc_row_t *row = calloc(1, sizeof *row);

        if (!row) {
            fprintf(stderr, "mtop: --compare: out of memory\n");
            goto done;
        }
        snprintf(row->name, sizeof row->name, "%s", ra.procs[i].name);
        row->has_a = 1;
        row->a = ra.procs[i].st;
        if (map_put(&combined, row->name, row)) {
            free(row);
            fprintf(stderr, "mtop: --compare: out of memory\n");
            goto done;
        }
    }
    for (size_t i = 0; i < rb.nprocs; i++) {
        proc_row_t *row = map_get(&combined, rb.procs[i].name);

        if (!row) {
            row = calloc(1, sizeof *row);
            if (!row) {
                fprintf(stderr, "mtop: --compare: out of memory\n");
                goto done;
            }
            snprintf(row->name, sizeof row->name, "%s", rb.procs[i].name);
            if (map_put(&combined, row->name, row)) {
                free(row);
                fprintf(stderr, "mtop: --compare: out of memory\n");
                goto done;
            }
        }
        row->has_b = 1;
        row->b = rb.procs[i].st;
    }
    nrows = combined.len;
    by_cpu = calloc(nrows ? nrows : 1, sizeof *by_cpu);
    by_rss = calloc(nrows ? nrows : 1, sizeof *by_rss);
    if (!by_cpu || !by_rss) {
        fprintf(stderr, "mtop: --compare: out of memory\n");
        goto done;
    }
    k = 0;
    for (size_t s = 0; s < combined.cap; s++) {
        if (combined.slots[s])
            by_cpu[k++] = combined.slots[s]->value;
    }
    memcpy(by_rss, by_cpu, nrows * sizeof *by_rss);
    qsort(by_cpu, nrows, sizeof *by_cpu, cmp_cpu_change);
    qsort(by_rss, nrows, sizeof *by_rss, cmp_rss_change);
    if (json)
        print_json(a, b, &ra, &rb, by_cpu, nrows);
    else
        print_text(a, b, &ra, &rb, by_cpu, by_rss, nrows);
    rc = 0;

done:
    free(by_cpu);
    free(by_rss);
    map_destroy(&combined);
    recording_free(&rb);
    recording_free(&ra);
    return rc;
}
