/*
 * proc.h - one proc_t per process, /proc/<pid> reading, CPU/memory
 * percentages, and sorting. The previous-frame samples live in a
 * proc_state_t owned by the caller (see snapshot.c).
 */
#ifndef MTOP_PROC_H
#define MTOP_PROC_H

#include <stddef.h>
#include <sys/types.h>

/* proc_t.flags */
#define PROC_F_KTHREAD (1u << 0)   /* kernel thread (PF_KTHREAD in stat flags) */

/*
 * 1.1: one engine of a DRM client, as read from /proc/<pid>/fdinfo/<fd>.
 * The key is a hash of the drm-client-id and the engine name, so two
 * clients of the same process (or two GPUs) never mix their counters.
 * drm-engine-* is cumulative nanoseconds; xe may report drm-cycles-* and
 * drm-total-cycles-* instead, from which the same percentage is derived.
 */
#define PROC_GPU_MAX_ENG 8

typedef struct {
    unsigned long long key;
    unsigned long long ns;      /* drm-engine-<name>               */
    unsigned long long cycles;  /* drm-cycles-<name> (xe)          */
    unsigned long long total;   /* drm-total-cycles-<name> (xe)    */
    unsigned capacity;          /* drm-engine-capacity-<name>, 0=1 */
    unsigned char have_ns;
    unsigned char have_cycles;
    unsigned char have_total;
} gpu_eng_t;

typedef struct {
    int pid;
    int ppid;                             /* parent pid, stat field 4 */
    unsigned flags;                       /* PROC_F_*                 */
    char comm[64];
    char state;
    uid_t uid;
    long priority, nice;
    int nthreads;                         /* stat field 20 (phase 3)  */
    /* phase 5: only valid when the matching PROC_NEED_* was asked for */
    int tgid;                             /* thread group (= pid for a
                                             process; the owner process
                                             for a thread entry)        */
    int nfds;                             /* NEED_FDS, -1 unreadable  */
    unsigned long long io_read, io_write; /* NEED_IO: cumulative read_bytes /
                                             write_bytes; ULLONG_MAX
                                             when unknown              */
    double io_rrate, io_wrate;            /* NEED_IO: bytes/s since the
                                             previous frame, -1 unknown */
    unsigned long long pss, swap;         /* NEED_SMAPS: bytes; ULLONG_MAX
                                             when unknown              */
    /* 1.1 */
    double gpu;                           /* NEED_GPU: % of the busiest
                                             GPU engine the process used
                                             since the previous frame
                                             (fdinfo drm-engine-*), -1
                                             unknown / no GPU client   */
    unsigned long long gpu_mem;           /* NEED_GPU: resident drm-resident-*
                                             bytes (drm-memory-* when the
                                             kernel has no resident lines),
                                             ULLONG_MAX unknown        */
    unsigned char gpu_scanned;            /* NEED_GPU was read this frame */
    unsigned char gpu_neng;               /* entries used in gpu_eng      */
    double gpu_time;                      /* mono() of the gpu_eng read   */
    gpu_eng_t gpu_eng[PROC_GPU_MAX_ENG];
    double net_rx, net_tx;                /* NEED_NET: TCP bytes/s of
                                             the process's sockets since
                                             the previous frame, -1
                                             unknown (see netproc.h)   */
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
    unsigned long long io_read, io_write;
    double io_time;
    unsigned long long ticks;
    unsigned long long pss, swap;   /* last values read, carried between
                                       the spaced-out smaps passes      */
    /* 1.1: last GPU sample, carried across the spaced-out fdinfo passes */
    double gpu, gpu_time;
    unsigned long long gpu_mem;
    unsigned char gpu_neng;
    gpu_eng_t gpu_eng[PROC_GPU_MAX_ENG];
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

/*
 * Extra data a collector can ask for, so a frame only reads the files the
 * visible columns need. CMDLINE is served by cmdline.c on demand.
 */
#define PROC_NEED_SHR     (1u << 0)
#define PROC_NEED_CMDLINE (1u << 1)
#define PROC_NEED_IO      (1u << 2)
#define PROC_NEED_FDS     (1u << 3)   /* phase 5: count /proc/<pid>/fd   */
#define PROC_NEED_SMAPS   (1u << 4)   /* phase 5: pss, swap              */
#define PROC_NEED_CGROUP  (1u << 5)   /* phase 5: cgroup_get() is warm   */
#define PROC_NEED_THREADS (1u << 6)   /* phase 5: one entry per thread
                                         (/proc/<pid>/task/<tid>) instead
                                         of one per process; pid = tid,
                                         tgid = owner process           */
#define PROC_NEED_GPU     (1u << 7)   /* 1.1: /proc/<pid>/fdinfo drm-*   */
#define PROC_NEED_NET     (1u << 8)   /* 1.1: TCP bytes per process
                                         (netproc.c, sock_diag)        */
#define PROC_NEED_DEFAULT PROC_NEED_SHR

void proc_list_init(proc_list_t *l);
void proc_list_free(proc_list_t *l);
void proc_state_init(proc_state_t *st);
void proc_state_free(proc_state_t *st);

/* Read /proc/<pid>/{stat,statm,status}. Returns 0 on success. */
int read_one_proc(int pid, proc_t *p);

/* Same, but statm (and thus SHR) is only read when need & PROC_NEED_SHR.
 * Without it, vsize and rss come from stat. */
int read_one_proc_ex(int pid, proc_t *p, unsigned need);

/* Read starttime (field 22) of a single process, 0 if it is gone. */
unsigned long long proc_starttime(int pid);

/*
 * Same read, but returns 0/-1 and leaves errno from the failing step:
 * ENOENT/ESRCH when the process is gone, EACCES/EPERM when /proc hides it
 * (hidepid, containers). setup_watch() uses this to report the right reason.
 */
int proc_starttime_ex(int pid, unsigned long long *out);

/*
 * Test hooks for the fuzz/replay harnesses (tests/fuzz): parse one
 * /proc/<pid>/stat or /proc/<pid>/statm line. Return 0 or -1.
 */
int proc_parse_stat_line(const char *buf, proc_t *p,
                         unsigned long long *rss_pages);
int proc_parse_statm_line(const char *buf, unsigned long long *size,
                          unsigned long long *res, unsigned long long *shr);

/*
 * Send sig only if the process still has the given starttime, so a recycled
 * PID is never hit. A pidfd (when the kernel has it) binds the identity to
 * the descriptor. Returns 0 on success, -1 and sets errno otherwise; a
 * vanished or replaced process gives ESRCH, a synthetic --proc-root gives
 * EPERM (a fixture PID is never a real target).
 */
int proc_signal_checked(int pid, unsigned long long starttime, int sig);

/*
 * setpriority() to nice, with the same starttime check and synthetic-root
 * refusal. Returns 0, or -1 and errno (ESRCH if gone or replaced, EACCES/
 * EPERM when not allowed, e.g. an unprivileged user lowering the nice
 * value; EPERM for a synthetic --proc-root).
 */
int proc_renice_checked(int pid, unsigned long long starttime, int nice);

/* Number of open descriptors (entries of /proc/<pid>/fd), -1 if unreadable.
 * Not part of the per-frame scan: only called for watched processes. */
int proc_count_fds(int pid);

/*
 * Walk /proc, read every numeric PID and fill l. Also counts task states.
 * Returns 0 on success, -1 if /proc could not be opened.
 */
int scan_procs(proc_list_t *l, int *nrun, int *nsleep, int *nstop, int *nzomb);

/* Same as scan_procs(), with an explicit set of PROC_NEED_* extra data. */
int scan_procs_ex(proc_list_t *l, int *nrun, int *nsleep, int *nstop,
                  int *nzomb, unsigned need);

/*
 * Number of processes the last scan_procs_ex() found but could not read
 * because stat/statm/status answered EACCES or EPERM (hidepid, containers
 * without permission). Reset at the start of every scan.
 */
int proc_scan_denied(void);

/*
 * Compute pcpu and pmem for every entry in l.
 *
 *   dt            total system jiffies since the previous frame (0 = none)
 *   mem_total_kb  MemTotal in kB, for pmem
 *   ncpu          online CPUs, so 100% means one saturated core
 *   need          PROC_NEED_* the frame asked for: GPU values are only
 *                 carried from prev_t while the frame still wants them
 */
void compute_proc_pct(proc_list_t *l, proc_state_t *st,
                      unsigned long long dt, unsigned long long mem_total_kb,
                      int ncpu, unsigned need);

/* Copy l into st for the next frame's delta, then mark have_prev. */
void proc_state_save(proc_state_t *st, const proc_list_t *l);

/*
 * Sort criterion: 'P' cpu, 'M' memory, 'T' time, 'N' pid. cmp_proc() takes
 * the criterion explicitly; proc_sort() is the qsort wrapper.
 */
int cmp_proc(const proc_t *a, const proc_t *b, int key);
void proc_sort(proc_list_t *l, int key);

#endif /* MTOP_PROC_H */
