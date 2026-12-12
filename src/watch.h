/*
 * watch.h - the list of watched processes (phase 3): a small fixed table,
 * each entry identified by (pid, starttime) with a ring buffer of samples
 * per metric. watch_update() runs after every refresh; it only touches /proc
 * for the fd count of the watched processes, everything else comes from the
 * snapshot. No allocation after watch_init().
 */
#ifndef MTOP_WATCH_H
#define MTOP_WATCH_H

#include <stddef.h>
#include <time.h>

#include "snapshot.h"

#define WATCH_MAX  16       /* watched processes                 */
#define WATCH_HIST 120      /* samples kept per metric           */

enum {
    WATCH_CPU,              /* %CPU (100 = one core)             */
    WATCH_RSS,              /* resident memory, bytes            */
    WATCH_THREADS,          /* number of threads                 */
    WATCH_FDS,              /* open descriptors, -1 = unreadable */
    WATCH_NMETRICS
};

typedef struct {
    int pid;
    unsigned long long starttime;
    char comm[64];
    int alive;              /* 0 once it disappeared                         */
    time_t died;            /* wall-clock time it was first seen gone, or 0  */
    int by_name;            /* added by --watch-name, not by hand            */
    int count;              /* valid samples, <= WATCH_HIST                  */
    int head;               /* next slot to write                            */
    double hist[WATCH_NMETRICS][WATCH_HIST];
} watch_t;

/*
 * Add a process. comm may be NULL (filled at the next update). Returns 0,
 * 1 if it was already watched, -1 if the table is full.
 */
int watch_add(int pid, unsigned long long starttime, const char *comm);

/* Remove by pid (alive or dead). Returns 0, or -1 if not watched. */
int watch_remove(int pid);

/* Watched (by pid, any state)? */
int watch_contains(int pid);

/* Watched with this exact identity? Used by the only-watched filter so a
 * recycled PID is not mistaken for the process the user selected. */
int watch_contains_id(int pid, unsigned long long starttime);

/*
 * Also watch every process whose comm contains pattern (case-insensitive),
 * including ones that start later. "" turns it off. Processes added this way
 * are not re-added after watch_remove() of the same (pid, starttime).
 */
void watch_set_name(const char *pattern);
const char *watch_name(void);

/* Append one sample per live entry from s; mark the ones that vanished. */
void watch_update(const snapshot_t *s);

/* Entries in insertion order. */
int watch_count(void);
const watch_t *watch_get(int i);

/* Sample k of metric m, k = 0 the oldest, count - 1 the newest. */
double watch_value(const watch_t *w, int m, int k);

/*
 * Pop the next "process gone" event as one English line, e.g.
 * "watched process 1234 (firefox) exited at 14:03:27". Returns 1 if a line
 * was written, 0 when there are none left.
 */
int watch_take_event(char *buf, size_t n);

/* Drop every dead entry. */
void watch_forget_dead(void);

void watch_free(void);

#endif /* MTOP_WATCH_H */
