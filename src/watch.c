/*
 * watch.c - watched processes: a small fixed table keyed by (pid, starttime),
 * with a ring of samples per metric. Sampling only reads /proc for the fd
 * count of a watched process; everything else comes from the snapshot.
 */
#define _GNU_SOURCE

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "watch.h"

#include "proc.h"

#define WATCH_EVENTS 8      /* pending "process gone" lines          */
#define WATCH_IGNORE 32     /* hand-removed (pid, starttime) pairs   */

typedef struct {
    int pid;
    unsigned long long starttime;
} ignore_t;

typedef struct {
    char text[128];
} watch_event_t;

static watch_t table[WATCH_MAX];
static int nwatch;
static char name_pat[64];

static ignore_t ignored[WATCH_IGNORE];
static int nignore;

static watch_event_t events[WATCH_EVENTS];
static int ev_head, ev_tail, ev_count;

static unsigned char fold(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') ? (unsigned char)(c + 32) : c;
}

static int ignore_find(int pid, unsigned long long starttime)
{
    int i;

    for (i = 0; i < nignore; i++)
        if (ignored[i].pid == pid && ignored[i].starttime == starttime)
            return i;
    return -1;
}

static void ignore_add(int pid, unsigned long long starttime)
{
    if (ignore_find(pid, starttime) >= 0)
        return;
    if (nignore == WATCH_IGNORE) {
        memmove(&ignored[0], &ignored[1],
                (WATCH_IGNORE - 1) * sizeof ignored[0]);
        nignore--;
    }
    ignored[nignore].pid = pid;
    ignored[nignore].starttime = starttime;
    nignore++;
}

static void ignore_forget(int pid, unsigned long long starttime)
{
    int i = ignore_find(pid, starttime);

    if (i >= 0)
        ignored[i] = ignored[--nignore];
}

static int name_matches(const char *comm)
{
    size_t plen = strlen(name_pat);
    const char *h;

    if (plen == 0)
        return 0;
    for (h = comm; *h; h++) {
        size_t k = 0;

        while (k < plen && h[k] && fold((unsigned char)h[k]) ==
                                          fold((unsigned char)name_pat[k]))
            k++;
        if (k == plen)
            return 1;
    }
    return 0;
}

static void set_comm(watch_t *w, const char *comm)
{
    if (!comm)
        return;
    snprintf(w->comm, sizeof w->comm, "%s", comm);
}

static int add_internal(int pid, unsigned long long starttime,
                        const char *comm, int by_name)
{
    watch_t *w;
    int empty = -1;
    int i;

    /* Reuse a dead row for the same pid: that is what lets --watch-name
     * pick up a new process whose pid matches an entry that already died. */
    for (i = 0; i < nwatch; i++) {
        if (table[i].pid != pid)
            continue;
        if (table[i].starttime == starttime && table[i].alive)
            return 1;
        if (!table[i].alive)
            empty = i;
    }
    if (empty >= 0) {
        w = &table[empty];
    } else {
        if (nwatch >= WATCH_MAX)
            return -1;
        w = &table[nwatch++];
    }
    memset(w, 0, sizeof *w);
    w->pid = pid;
    w->starttime = starttime;
    w->alive = 1;
    w->by_name = by_name != 0;
    set_comm(w, comm);
    return 0;
}

int watch_add(int pid, unsigned long long starttime, const char *comm)
{
    /* A manual add overrides an earlier hand removal. */
    ignore_forget(pid, starttime);
    return add_internal(pid, starttime, comm, 0);
}

int watch_remove(int pid)
{
    int i;

    for (i = 0; i < nwatch; i++)
        if (table[i].pid == pid) {
            /* The name rule must not bring this very process back. */
            ignore_add(table[i].pid, table[i].starttime);
            memmove(&table[i], &table[i + 1],
                    (size_t)(nwatch - i - 1) * sizeof table[0]);
            nwatch--;
            return 0;
        }
    return -1;
}

int watch_contains(int pid)
{
    int i;

    for (i = 0; i < nwatch; i++)
        if (table[i].pid == pid)
            return 1;
    return 0;
}

int watch_contains_id(int pid, unsigned long long starttime)
{
    int i;

    for (i = 0; i < nwatch; i++)
        if (table[i].pid == pid && table[i].starttime == starttime)
            return 1;
    return 0;
}

void watch_set_name(const char *pattern)
{
    snprintf(name_pat, sizeof name_pat, "%s", pattern ? pattern : "");
}

const char *watch_name(void)
{
    return name_pat;
}

static void push_sample(watch_t *w, const proc_t *p, int fds)
{
    w->hist[WATCH_CPU][w->head] = p->pcpu;
    w->hist[WATCH_RSS][w->head] = (double)p->rss;
    w->hist[WATCH_THREADS][w->head] = (double)p->nthreads;
    w->hist[WATCH_FDS][w->head] = (double)fds;
    w->head++;
    if (w->head == WATCH_HIST)
        w->head = 0;
    if (w->count < WATCH_HIST)
        w->count++;
}

static void queue_event(const watch_t *w, time_t when)
{
    struct tm tmv;
    char clock[16];
    watch_event_t *e;

    if (localtime_r(&when, &tmv) != NULL)
        strftime(clock, sizeof clock, "%H:%M:%S", &tmv);
    else
        snprintf(clock, sizeof clock, "?");

    if (ev_count == WATCH_EVENTS) {
        ev_head = (ev_head + 1) % WATCH_EVENTS;   /* drop the oldest */
        ev_count--;
    }
    e = &events[ev_tail];
    ev_tail = (ev_tail + 1) % WATCH_EVENTS;
    ev_count++;
    snprintf(e->text, sizeof e->text,
             "watched process %d (%s) exited at %s",
             w->pid, w->comm[0] ? w->comm : "?", clock);
}

void watch_update(const snapshot_t *s)
{
    int found[WATCH_MAX];
    int j;
    size_t k;

    if (!s)
        return;

    /* Name rule first, so a new match also gets its first sample now. */
    if (name_pat[0]) {
        for (k = 0; k < s->nprocs; k++) {
            const proc_t *p = &s->procs[k];

            if (watch_contains_id(p->pid, p->starttime))
                continue;
            if (ignore_find(p->pid, p->starttime) >= 0)
                continue;
            if (!name_matches(p->comm))
                continue;
            if (add_internal(p->pid, p->starttime, p->comm, 1) < 0)
                break;
        }
    }

    for (j = 0; j < nwatch; j++)
        found[j] = 0;

    /*
     * The snapshot is not sorted by pid, so match every live entry in one
     * linear pass. WATCH_MAX is 16; the nested loop stays cheap.
     */
    for (k = 0; k < s->nprocs; k++) {
        const proc_t *p = &s->procs[k];

        for (j = 0; j < nwatch; j++) {
            watch_t *w = &table[j];

            if (!w->alive || found[j] || w->pid != p->pid)
                continue;
            if (w->starttime != p->starttime)
                continue;       /* a recycled PID is a different process */

            found[j] = 1;
            if (!w->comm[0])
                set_comm(w, p->comm);
            /* a zombie has no memory or descriptors left: a sample now
             * would end every sparkline in a false drop to zero */
            if (p->state != 'Z')
                push_sample(w, p, proc_count_fds(p->pid));
        }
    }

    for (j = 0; j < nwatch; j++) {
        watch_t *w = &table[j];

        if (!w->alive || found[j])
            continue;
        w->alive = 0;
        w->died = time(NULL);
        queue_event(w, w->died);
    }
}

int watch_count(void)
{
    return nwatch;
}

const watch_t *watch_get(int i)
{
    return (i >= 0 && i < nwatch) ? &table[i] : NULL;
}

double watch_value(const watch_t *w, int m, int k)
{
    int slot;

    if (!w || m < 0 || m >= WATCH_NMETRICS || k < 0 || k >= w->count)
        return 0.0;
    slot = (w->head - w->count + k + WATCH_HIST) % WATCH_HIST;
    return w->hist[m][slot];
}

int watch_take_event(char *buf, size_t n)
{
    if (ev_count == 0 || !buf || n == 0)
        return 0;
    snprintf(buf, n, "%s", events[ev_head].text);
    ev_head = (ev_head + 1) % WATCH_EVENTS;
    ev_count--;
    return 1;
}

void watch_forget_dead(void)
{
    int i, out = 0;

    for (i = 0; i < nwatch; i++)
        if (table[i].alive)
            table[out++] = table[i];
    nwatch = out;
}

void watch_free(void)
{
    memset(table, 0, sizeof table);
    nwatch = 0;
    memset(name_pat, 0, sizeof name_pat);
    memset(ignored, 0, sizeof ignored);
    nignore = 0;
    memset(events, 0, sizeof events);
    ev_head = ev_tail = ev_count = 0;
}
