/*
 * snapshot.c - glues sysinfo + proc into one frame. The previous-sample
 * state lives here, outside the UI.
 */
#define _GNU_SOURCE

#include "snapshot.h"

#include <stdlib.h>
#include <string.h>

#include "cmdline.h"
#include "procinfo.h"
#include "util.h"

static sysinfo_state_t g_sys;
static proc_state_t g_proc;
static proc_list_t g_list;

/* Raw cpuN samples from the last frame, reused across frames. */
static cpu_lines_t g_stat_lines;

/*
 * Previous per-core sample, indexed by the cpuN id. Holes are expected
 * (hotplug), hence the valid flag and the id-indexed map instead of matching
 * by position.
 */
typedef struct {
    cpustat_t st;
    unsigned char valid;
} core_prev_t;

static core_prev_t *g_core_prev;
static int g_cap_core_prev;
static int g_have_core_prev;

/* Public cpu_core_t array handed to the UI, grown only when the count grows. */
static cpu_core_t *g_cores;
static int g_cap_cores;

void snapshot_init(snapshot_t *s)
{
    memset(s, 0, sizeof *s);
    sysinfo_state_init(&g_sys);
    proc_state_init(&g_proc);
    proc_list_init(&g_list);
    cpu_lines_init(&g_stat_lines);
    s->ncpu = (int)sysconst()->ncpu;
}

void snapshot_free(snapshot_t *s)
{
    cgroup_free();
    proc_list_free(&g_list);
    proc_state_free(&g_proc);
    cpu_lines_free(&g_stat_lines);
    free(g_core_prev);
    g_core_prev = NULL;
    g_cap_core_prev = 0;
    g_have_core_prev = 0;
    free(g_cores);
    g_cores = NULL;
    g_cap_cores = 0;
    memset(s, 0, sizeof *s);
}

static int ensure_core_prev(int id)
{
    int cap, i;
    core_prev_t *p;

    if (id < g_cap_core_prev)
        return 0;
    cap = g_cap_core_prev ? g_cap_core_prev : 16;
    while (cap <= id) {
        if (cap >= (1 << 30))
            return -1;
        cap *= 2;
    }
    p = realloc(g_core_prev, (size_t)cap * sizeof *p);
    if (!p)
        return -1;
    for (i = g_cap_core_prev; i < cap; i++) {
        memset(&p[i].st, 0, sizeof p[i].st);
        p[i].valid = 0;
    }
    g_core_prev = p;
    g_cap_core_prev = cap;
    return 0;
}

/*
 * Turn the raw cpuN samples of this frame into percentages. The first frame
 * averages from boot, exactly like the aggregate line; later frames use the
 * delta against the same cpu id. A core that appears or disappears simply
 * gets a fresh sample (hotplug) and its id is never used as an array index
 * without a bounds check.
 */
static void snapshot_update_cores(snapshot_t *s)
{
    int n = g_stat_lines.n;
    int i;

    if (n < 0)
        n = 0;
    if (n > g_cap_cores) {
        cpu_core_t *p = realloc(g_cores, (size_t)n * sizeof *p);

        if (!p) {
            s->cores = NULL;
            s->ncores = 0;
            return;
        }
        g_cores = p;
        g_cap_cores = n;
    }

    for (i = 0; i < n; i++) {
        int id = g_stat_lines.items[i].id;

        if (id >= 0 && ensure_core_prev(id) != 0) {
            s->cores = NULL;
            s->ncores = 0;
            return;
        }
    }

    for (i = 0; i < n; i++) {
        const cpu_line_t *cur = &g_stat_lines.items[i];
        cpu_core_t *out = &g_cores[i];
        cpustat_t prev;
        unsigned long long nt, pt;
        int has_prev;

        has_prev = g_have_core_prev && cur->id >= 0 &&
                   cur->id < g_cap_core_prev && g_core_prev[cur->id].valid;
        if (has_prev)
            prev = g_core_prev[cur->id].st;
        else
            memset(&prev, 0, sizeof prev);

        out->id = cur->id;
        cpu_pct_from_delta(&cur->st, &prev, out->pct);

        nt = cpu_total(&cur->st);
        pt = cpu_total(&prev);
        out->busy = nt > pt ? 100.0 - out->pct[3] : 0.0;
        if (out->busy < 0.0)
            out->busy = 0.0;
        else if (out->busy > 100.0)
            out->busy = 100.0;
    }

    /* This frame becomes the previous one; gone cores stop being valid. */
    for (i = 0; i < g_cap_core_prev; i++)
        g_core_prev[i].valid = 0;
    for (i = 0; i < n; i++) {
        int id = g_stat_lines.items[i].id;

        if (id >= 0 && id < g_cap_core_prev) {
            g_core_prev[id].st = g_stat_lines.items[i].st;
            g_core_prev[id].valid = 1;
        }
    }
    g_have_core_prev = 1;

    s->cores = g_cores;
    s->ncores = n;
}

void snapshot_refresh(snapshot_t *s, int sort_key)
{
    snapshot_refresh_ex(s, sort_key, PROC_NEED_DEFAULT);
}

#define SMAPS_PERIOD 5.0

void snapshot_refresh_ex(snapshot_t *s, int sort_key, unsigned need)
{
    unsigned long long dt = 0;

    sysinfo_refresh_lines(&g_sys, &s->mem, s->load, &s->uptime, s->cpu_pct,
                          &dt, &g_stat_lines);
    snapshot_update_cores(s);

    /*
     * smaps_rollup makes the kernel walk every mapping of the process: about
     * 0.35 ms each, 170 ms a frame with 500 processes. The PSS and SWAP
     * columns are read every SMAPS_PERIOD seconds instead, and the values in
     * between are the last ones read (compute_proc_pct carries them).
     */
    if (need & PROC_NEED_SMAPS) {
        static double smaps_at = -1e9;
        double now = mono();

        if (now - smaps_at >= SMAPS_PERIOD)
            smaps_at = now;
        else
            need &= ~PROC_NEED_SMAPS;
    }

    scan_procs_ex(&g_list, &s->nrun, &s->nsleep, &s->nstop, &s->nzomb, need);
    /* One command-line cache sweep per frame, tied to this frame's processes. */
    cmdline_gc(g_list.items, g_list.n);
    cgroup_gc(g_list.items, g_list.n);
    compute_proc_pct(&g_list, &g_proc, dt, s->mem.total, s->ncpu);
    proc_state_save(&g_proc, &g_list);
    g_proc.have_prev = 1;

    proc_sort(&g_list, sort_key);

    s->procs = g_list.items;
    s->nprocs = g_list.n;
    s->ncpu = (int)sysconst()->ncpu;
}

void snapshot_sort(snapshot_t *s, int sort_key)
{
    proc_sort(&g_list, sort_key);
    s->procs = g_list.items;
    s->nprocs = g_list.n;
}

/*
 * qsort() has no user argument, and the project is deliberately
 * single-threaded, so the comparator context lives in module statics. The pid
 * tie-break is always ascending so the list is deterministic between frames.
 */
static proc_cmp_fn g_sort_cmp;
static int g_sort_desc;

static int sort_by_thunk(const void *a, const void *b)
{
    const proc_t *x = a;
    const proc_t *b_ = b;
    int r = g_sort_cmp(x, b_);

    if (r == 0)
        return (x->pid > b_->pid) - (x->pid < b_->pid);
    /* Normalise so negating INT_MIN in the descending path cannot overflow. */
    if (g_sort_desc)
        return r > 0 ? -1 : 1;
    return r < 0 ? -1 : 1;
}

void snapshot_sort_by(snapshot_t *s, proc_cmp_fn cmp, int descending)
{
    if (!cmp || s->nprocs < 2)
        return;
    g_sort_cmp = cmp;
    g_sort_desc = descending;
    qsort(s->procs, s->nprocs, sizeof *s->procs, sort_by_thunk);
}
