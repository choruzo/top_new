/*
 * marks.c - the marked processes (see marks.h).
 */
#include "marks.h"

static mark_t g_marks[MARKS_MAX];
static int g_n;

static int find(int pid, unsigned long long starttime)
{
    int i;

    for (i = 0; i < g_n; i++)
        if (g_marks[i].pid == pid && g_marks[i].starttime == starttime)
            return i;
    return -1;
}

int marks_toggle(int pid, unsigned long long starttime)
{
    int i = find(pid, starttime);

    if (i >= 0) {
        g_marks[i] = g_marks[--g_n];
        return 0;
    }
    if (g_n >= MARKS_MAX)
        return -1;
    g_marks[g_n].pid = pid;
    g_marks[g_n].starttime = starttime;
    g_n++;
    return 1;
}

int marks_has(int pid, unsigned long long starttime)
{
    return g_n > 0 && find(pid, starttime) >= 0;
}

int marks_count(void)
{
    return g_n;
}

const mark_t *marks_get(int i)
{
    return (i >= 0 && i < g_n) ? &g_marks[i] : NULL;
}

void marks_clear(void)
{
    g_n = 0;
}

int snap_pid_sorted(const snapshot_t *s)
{
    size_t i;

    for (i = 1; i < s->nprocs; i++)
        if (s->procs[i - 1].pid > s->procs[i].pid)
            return 0;
    return 1;
}

const proc_t *snap_find(const snapshot_t *s, int pid,
                        unsigned long long starttime, int sorted)
{
    const proc_t *p = NULL;

    if (sorted) {
        size_t lo = 0, hi = s->nprocs;

        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2;

            if (s->procs[mid].pid == pid) {
                p = &s->procs[mid];
                break;
            }
            if (s->procs[mid].pid < pid)
                lo = mid + 1;
            else
                hi = mid;
        }
    } else {
        size_t i;

        for (i = 0; i < s->nprocs && !p; i++)
            if (s->procs[i].pid == pid)
                p = &s->procs[i];
    }
    if (p && starttime && p->starttime != starttime)
        return NULL;
    return p;
}

int marks_prune(const snapshot_t *s)
{
    int i = 0, dropped = 0, sorted;

    if (g_n == 0)
        return 0;
    sorted = snap_pid_sorted(s);
    while (i < g_n) {
        if (snap_find(s, g_marks[i].pid, g_marks[i].starttime, sorted)) {
            i++;
        } else {
            g_marks[i] = g_marks[--g_n];
            dropped++;
        }
    }
    return dropped;
}
