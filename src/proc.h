/*
 * proc.h - one proc_t per process, /proc/<pid> reading, CPU/memory
 * percentages, and sorting. The previous-frame samples live in a
 * proc_state_t owned by the caller (see snapshot.c).
 */
#ifndef MTOP_PROC_H
#define MTOP_PROC_H

#include <stddef.h>
#include <sys/types.h>

typedef struct {
    int pid;
    char comm[64];
    char state;
    uid_t uid;
    long priority, nice;
    unsigned long long utime, stime;      /* cumulative ticks       */
    unsigned long long starttime;         /* ticks since boot       */
    unsigned long long vsize;             /* bytes                  */
    unsigned long long rss, shr;          /* bytes                  */
    double pcpu, pmem;
} proc_t;

/* The bits of a process that matter for the next frame's delta. */
typedef struct {
    int pid;
    unsigned long long starttime;
    unsigned long long ticks;
} prev_t;

/* Growable array of proc_t, reused across frames. */
typedef struct {
    proc_t *items;
    size_t n;
    size_t cap;
} proc_list_t;

/* Previous-frame snapshot of all processes. */
typedef struct {
    prev_t *items;
    size_t n;
    int have_prev;
} proc_state_t;

void proc_list_init(proc_list_t *l);
void proc_list_free(proc_list_t *l);
void proc_state_init(proc_state_t *st);
void proc_state_free(proc_state_t *st);

/* Read /proc/<pid>/{stat,statm,status}. Returns 0 on success. */
int read_one_proc(int pid, proc_t *p);

/* Read starttime (field 22) of a single process, 0 if it is gone. */
unsigned long long proc_starttime(int pid);

/*
 * Send sig only if the process still has the given starttime, so a recycled
 * PID is never hit. Returns 0 on success, -1 and sets errno otherwise; a
 * vanished or replaced process gives ESRCH.
 */
int proc_signal_checked(int pid, unsigned long long starttime, int sig);

/*
 * Walk /proc, read every numeric PID and fill l. Also counts task states.
 * Returns 0 on success, -1 if /proc could not be opened.
 */
int scan_procs(proc_list_t *l, int *nrun, int *nsleep, int *nstop, int *nzomb);

/*
 * Compute pcpu and pmem for every entry in l.
 *
 *   dt            total system jiffies since the previous frame (0 = none)
 *   mem_total_kb  MemTotal in kB, for pmem
 *   ncpu          online CPUs, so 100% means one saturated core
 */
void compute_proc_pct(proc_list_t *l, proc_state_t *st,
                      unsigned long long dt, unsigned long long mem_total_kb,
                      int ncpu);

/* Copy l into st for the next frame's delta, then mark have_prev. */
void proc_state_save(proc_state_t *st, const proc_list_t *l);

/*
 * Sort criterion: 'P' cpu, 'M' memory, 'T' time, 'N' pid. cmp_proc() takes
 * the criterion explicitly; proc_sort() is the qsort wrapper.
 */
int cmp_proc(const proc_t *a, const proc_t *b, int key);
void proc_sort(proc_list_t *l, int key);

#endif /* MTOP_PROC_H */
