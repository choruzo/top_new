/*
 * marks.h - processes marked with Space, by (pid, starttime) so a recycled
 * PID is never treated as marked. A small fixed table: no allocation.
 * Signals, renice and kill apply to every mark when there is at least one.
 */
#ifndef MTOP_MARKS_H
#define MTOP_MARKS_H

#include "snapshot.h"

#define MARKS_MAX 256

typedef struct {
    int pid;
    unsigned long long starttime;
} mark_t;

/* Mark or unmark. Returns 1 if now marked, 0 if unmarked, -1 if full. */
int marks_toggle(int pid, unsigned long long starttime);

int marks_has(int pid, unsigned long long starttime);
int marks_count(void);
const mark_t *marks_get(int i);
void marks_clear(void);

/*
 * Drop marks whose process is gone or was replaced. Cheapest right after
 * collection, while s->procs is still in pid order (then it is a binary
 * search; any other order falls back to a linear one). Returns how many
 * were dropped.
 */
int marks_prune(const snapshot_t *s);

/* 1 if s->procs is in ascending pid order. O(n). */
int snap_pid_sorted(const snapshot_t *s);

/*
 * Process of (pid, starttime) in s, or NULL if gone or replaced
 * (starttime 0 matches any). sorted: s->procs is in pid order.
 */
const proc_t *snap_find(const snapshot_t *s, int pid,
                        unsigned long long starttime, int sorted);

#endif /* MTOP_MARKS_H */
