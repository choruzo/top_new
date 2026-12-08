/*
 * proc.c - per-process collection from /proc and the sorting rules.
 */
#define _GNU_SOURCE

#include "proc.h"

#include <dirent.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

void proc_list_init(proc_list_t *l)
{
    l->items = NULL;
    l->n = 0;
    l->cap = 0;
}

void proc_list_free(proc_list_t *l)
{
    free(l->items);
    proc_list_init(l);
}

void proc_state_init(proc_state_t *st)
{
    st->items = NULL;
    st->n = 0;
    st->have_prev = 0;
}

void proc_state_free(proc_state_t *st)
{
    free(st->items);
    proc_state_init(st);
}

int read_one_proc(int pid, proc_t *p)
{
    char path[MTOP_PATH_MAX], buf[8192];
    char *lp, *rp;
    unsigned long long rss_pages = 0, res_pages = 0, shr_pages = 0;
    long prio = 0, nice = 0;
    long page_size = sysconst()->page_size;
    int n;

    memset(p, 0, sizeof *p);
    p->pid = pid;

    if (proc_path(path, sizeof path, "%d/stat", pid) != 0)
        return -1;
    if (slurp(path, buf, sizeof buf) <= 0)
        return -1;

    lp = strchr(buf, '(');
    rp = strrchr(buf, ')');
    if (!lp || !rp || rp < lp)
        return -1;

    {
        size_t clen = (size_t)(rp - lp - 1);
        if (clen >= sizeof p->comm)
            clen = sizeof p->comm - 1;
        memcpy(p->comm, lp + 1, clen);
        p->comm[clen] = '\0';
    }

    /*
     * After ")" the fields are:
     *  3 state, 4 ppid, 5 pgrp, 6 session, 7 tty_nr, 8 tpgid, 9 flags,
     * 10 minflt, 11 cminflt, 12 majflt, 13 cmajflt, 14 utime, 15 stime,
     * 16 cutime, 17 cstime, 18 priority, 19 nice, 20 num_threads,
     * 21 itrealvalue, 22 starttime, 23 vsize, 24 rss
     */
    n = sscanf(rp + 2,
               "%c "
               "%*s %*s %*s %*s %*s %*s %*s %*s %*s %*s "  /*  4..13 */
               "%llu %llu "                                /* 14..15 */
               "%*s %*s "                                  /* 16..17 */
               "%ld %ld "                                  /* 18..19 */
               "%*s %*s "                                  /* 20..21 */
               "%llu %llu %llu",                           /* 22..24 */
               &p->state, &p->utime, &p->stime, &prio, &nice,
               &p->starttime, &p->vsize, &rss_pages);
    if (n < 8)
        return -1;

    p->priority = prio;
    p->nice = nice;
    p->rss = rss_pages * (unsigned long long)page_size;

    /*
     * statm can be gone even when stat was readable: the process died between
     * the two reads. Treat the whole entry as vanished instead of showing a
     * half-filled row.
     */
    if (proc_path(path, sizeof path, "%d/statm", pid) != 0)
        return -1;
    if (slurp(path, buf, sizeof buf) <= 0)
        return -1;
    {
        unsigned long long size_pages = 0;
        if (sscanf(buf, "%llu %llu %llu", &size_pages, &res_pages, &shr_pages) != 3)
            return -1;
        if (!p->vsize)
            p->vsize = size_pages * (unsigned long long)page_size;
        p->rss = res_pages * (unsigned long long)page_size;
        p->shr = shr_pages * (unsigned long long)page_size;
    }

    if (proc_path(path, sizeof path, "%d/status", pid) != 0)
        return 0;
    if (slurp(path, buf, sizeof buf) > 0) {
        char *u = strstr(buf, "Uid:");
        if (u) {
            unsigned uid = 0;
            if (sscanf(u, "Uid: %u", &uid) == 1)
                p->uid = (uid_t)uid;
        }
    }

    return 0;
}

/* Read field 22 of /proc/<pid>/stat. Returns 0 on success, -1 if it is gone. */
static int read_starttime(int pid, unsigned long long *out)
{
    char path[MTOP_PATH_MAX], buf[4096];
    char *rp;
    unsigned long long st = 0;

    if (proc_path(path, sizeof path, "%d/stat", pid) != 0)
        return -1;
    if (slurp(path, buf, sizeof buf) <= 0)
        return -1;
    rp = strrchr(buf, ')');
    if (!rp)
        return -1;
    if (sscanf(rp + 2,
               "%*c %*s %*s %*s %*s %*s %*s %*s %*s %*s "
               "%*s %*s %*s %*s %*s %*s %*s %*s %*s %llu", &st) != 1)
        return -1;
    *out = st;
    return 0;
}

unsigned long long proc_starttime(int pid)
{
    unsigned long long st = 0;

    if (read_starttime(pid, &st) != 0)
        return 0;
    return st;
}

int proc_signal_checked(int pid, unsigned long long starttime, int sig)
{
    unsigned long long now;

    if (pid <= 0) {
        errno = EINVAL;
        return -1;
    }
    if (read_starttime(pid, &now) != 0 || now != starttime) {
        /* gone, unreadable or the PID was recycled by another process */
        errno = ESRCH;
        return -1;
    }
    return kill(pid, sig);
}

int scan_procs(proc_list_t *l, int *nrun, int *nsleep, int *nstop, int *nzomb)
{
    DIR *d;
    struct dirent *de;

    l->n = 0;
    *nrun = *nsleep = *nstop = *nzomb = 0;

    d = opendir(proc_root());
    if (!d)
        return -1;

    while ((de = readdir(d)) != NULL) {
        proc_t p;

        if (!is_all_digits(de->d_name))
            continue;
        if (read_one_proc(atoi(de->d_name), &p) != 0)
            continue;

        if (l->n == l->cap) {
            size_t cap = l->cap ? l->cap * 2 : 256;
            proc_t *np = realloc(l->items, cap * sizeof *np);
            if (!np)
                break;
            l->items = np;
            l->cap = cap;
        }
        l->items[l->n++] = p;

        switch (p.state) {
        case 'R': (*nrun)++; break;
        case 'T': case 't': (*nstop)++; break;
        case 'Z': case 'X': (*nzomb)++; break;
        default: (*nsleep)++; break;
        }
    }
    closedir(d);
    return 0;
}

/*
 * Previous samples are kept sorted by (pid, starttime), so looking one up is
 * O(log n) instead of a linear scan over every process (which made the whole
 * frame O(n^2) with thousands of processes).
 */
static int cmp_prev(const void *a, const void *b)
{
    const prev_t *x = a;
    const prev_t *y = b;

    if (x->pid != y->pid)
        return x->pid < y->pid ? -1 : 1;
    if (x->starttime != y->starttime)
        return x->starttime < y->starttime ? -1 : 1;
    return 0;
}

static const prev_t *find_prev(const proc_state_t *st, int pid,
                               unsigned long long starttime)
{
    prev_t key;

    if (st->n == 0)
        return NULL;
    key.pid = pid;
    key.starttime = starttime;
    key.ticks = 0;
    return bsearch(&key, st->items, st->n, sizeof *st->items, cmp_prev);
}

void compute_proc_pct(proc_list_t *l, proc_state_t *st,
                      unsigned long long dt, unsigned long long mem_total_kb,
                      int ncpu)
{
    size_t i;
    double total_kb = (double)mem_total_kb;

    for (i = 0; i < l->n; i++) {
        proc_t *p = &l->items[i];
        const prev_t *pv;
        unsigned long long ticks = p->utime + p->stime;

        p->pcpu = 0.0;
        if (dt > 0) {
            pv = find_prev(st, p->pid, p->starttime);
            if (pv != NULL && ticks >= pv->ticks) {
                unsigned long long d = ticks - pv->ticks;
                /* 100% = one core saturated, so scale by the core count */
                p->pcpu = 100.0 * (double)d * (double)ncpu / (double)dt;
            } else if (!st->have_prev) {
                /* very first frame: average since boot, like top */
                p->pcpu = 100.0 * (double)ticks * (double)ncpu / (double)dt;
            }
        }

        p->pmem = total_kb > 0
                      ? 100.0 * (double)(p->rss / 1024ULL) / total_kb
                      : 0.0;
    }
}

void proc_state_save(proc_state_t *st, const proc_list_t *l)
{
    size_t i;

    if (st->n != l->n) {
        prev_t *np = realloc(st->items, (l->n ? l->n : 1) * sizeof *np);
        if (!np)
            return;
        st->items = np;
    }
    for (i = 0; i < l->n; i++) {
        st->items[i].pid = l->items[i].pid;
        st->items[i].starttime = l->items[i].starttime;
        st->items[i].ticks = l->items[i].utime + l->items[i].stime;
    }
    st->n = l->n;
    if (st->n > 1)
        qsort(st->items, st->n, sizeof *st->items, cmp_prev);
}

int cmp_proc(const proc_t *x, const proc_t *y, int key)
{
    int r = 0;

    switch (key) {
    case 'M':
        if (x->rss != y->rss) {
            r = (x->rss < y->rss) ? 1 : -1;
            break;
        }
        /* fall through */
    case 'P':
        if (x->pcpu != y->pcpu) {
            r = (x->pcpu < y->pcpu) ? 1 : -1;
            break;
        }
        if (x->rss != y->rss)
            r = (x->rss < y->rss) ? 1 : -1;
        break;
    case 'T':
        {
            unsigned long long xt = x->utime + x->stime;
            unsigned long long yt = y->utime + y->stime;
            if (xt != yt) {
                r = (xt < yt) ? 1 : -1;
                break;
            }
        }
        break;
    case 'N':
    default:
        break;
    }

    if (r == 0)
        return x->pid - y->pid;
    return r;
}

/* qsort() cannot take a third argument, so keep the key here. */
static int g_sort_key = 'P';

static int cmp_thunk(const void *a, const void *b)
{
    return cmp_proc(a, b, g_sort_key);
}

void proc_sort(proc_list_t *l, int key)
{
    g_sort_key = key;
    qsort(l->items, l->n, sizeof *l->items, cmp_thunk);
}
