/*
 * snapshot.c - glues sysinfo + proc into one frame. The previous-sample
 * state lives here, outside the UI.
 */
#define _GNU_SOURCE

#include "snapshot.h"

#include <string.h>

#include "util.h"

static sysinfo_state_t g_sys;
static proc_state_t g_proc;
static proc_list_t g_list;

void snapshot_init(snapshot_t *s)
{
    memset(s, 0, sizeof *s);
    sysinfo_state_init(&g_sys);
    proc_state_init(&g_proc);
    proc_list_init(&g_list);
    s->ncpu = (int)sysconst()->ncpu;
}

void snapshot_free(snapshot_t *s)
{
    proc_list_free(&g_list);
    proc_state_free(&g_proc);
    memset(s, 0, sizeof *s);
}

void snapshot_refresh(snapshot_t *s, int sort_key)
{
    snapshot_refresh_ex(s, sort_key, PROC_NEED_DEFAULT);
}

void snapshot_refresh_ex(snapshot_t *s, int sort_key, unsigned need)
{
    unsigned long long dt = 0;

    sysinfo_refresh(&g_sys, &s->mem, s->load, &s->uptime, s->cpu_pct, &dt);

    scan_procs_ex(&g_list, &s->nrun, &s->nsleep, &s->nstop, &s->nzomb, need);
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
 * STUB for the phase 1 contract: insertion sort, fine for testing the UI.
 * The data side replaces it with a proper implementation.
 */
void snapshot_sort_by(snapshot_t *s, proc_cmp_fn cmp, int descending)
{
    size_t i, j;

    for (i = 1; i < s->nprocs; i++) {
        proc_t key = s->procs[i];

        for (j = i; j > 0; j--) {
            const proc_t *a = &s->procs[j - 1];
            int r = cmp(a, &key);

            if (descending)
                r = -r;
            if (r == 0)
                r = a->pid - key.pid;
            if (r <= 0)
                break;
            s->procs[j] = s->procs[j - 1];
        }
        s->procs[j] = key;
    }
}
