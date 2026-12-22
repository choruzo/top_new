/*
 * procinfo.h - everything about ONE process, for the detail panel (phase 5).
 * Only the process being shown is read, and only when the panel refreshes,
 * so it may open several files that the per-frame scan never touches.
 *
 * A procinfo_t is a handle: open it for (pid, starttime), call
 * procinfo_refresh() every frame (rates and per-thread %CPU are computed
 * against the previous refresh), close it when the panel closes. Buffers
 * are allocated at open/grow time, not per refresh in steady state.
 *
 * Every field that may be unreadable (another user's process, an old
 * kernel, a vanished file) has a have_* flag; the UI shows "-" or
 * "permission denied" instead of guessing.
 */
#ifndef MTOP_PROCINFO_H
#define MTOP_PROCINFO_H

#include <stddef.h>
#include <sys/types.h>

#include "proc.h"

#define PI_TEXT_MAX 4096        /* cmdline, cwd, exe, cgroup (NUL incl.) */

/* have_* values */
enum { PI_NO = 0, PI_YES = 1, PI_DENIED = 2 };

typedef struct {
    int tid;
    char comm[64];
    char state;
    int processor;              /* last CPU it ran on (stat field 39)   */
    long priority, nice;
    unsigned long long ticks;   /* utime + stime                        */
    double pcpu;                /* since the previous refresh, -1 first */
} pi_thread_t;

typedef struct {
    /* identity */
    int pid;
    unsigned long long starttime;
    int alive;                  /* 0 once gone or replaced (PID reused) */

    /* /proc/<pid>/status and stat */
    char comm[64];
    char state;
    int ppid;
    uid_t ruid, euid;
    gid_t rgid, egid;
    long priority, nice;
    int nthreads;
    unsigned long long vsize, rss;               /* bytes             */
    unsigned long long vm_peak, vm_hwm;          /* bytes, 0 unknown  */
    unsigned long long vol_ctxt, invol_ctxt;     /* context switches  */
    double pcpu;                /* whole process, since last refresh  */
    unsigned long long utime, stime;             /* ticks             */

    /* text; "" when have_* is not PI_YES */
    int have_cmdline; char cmdline[PI_TEXT_MAX]; /* args joined by ' ' */
    int have_cwd;     char cwd[PI_TEXT_MAX];
    int have_exe;     char exe[PI_TEXT_MAX];     /* " (deleted)" kept  */
    int have_cgroup;  char cgroup[PI_TEXT_MAX];  /* v2 path, or v1 lines */
    char container[128];        /* "docker web-1 (0123456789ab)",
                                   "docker 3f2a9c1b", "podman ...",
                                   "lxc NAME", "k8s ...", "" if none */

    /* /proc/<pid>/io */
    int have_io;
    unsigned long long rchar, wchar, syscr, syscw, read_bytes, write_bytes;
    double read_rate, write_rate;   /* read_bytes/write_bytes per s, -1 */

    /* /proc/<pid>/smaps_rollup (else summed from smaps) */
    int have_mem;
    unsigned long long pss, swap, anon, file, shmem;   /* bytes */

    /* /proc/<pid>/fd */
    int have_fds;
    int nfds;

    /* /proc/<pid>/environ, only for processes of the same real uid as
     * mtop (else have_env = PI_DENIED). NUL-separated "K=V" entries. */
    int have_env;
    char *env;
    size_t env_len;

    /* /proc/<pid>/task/<tid>/stat, sorted by tid */
    pi_thread_t *threads;
    int nthreads_read;
} procinfo_t;

/* Open for (pid, starttime) and do a first refresh. NULL on allocation
 * failure only; a gone process gives a handle with alive = 0. */
procinfo_t *procinfo_open(int pid, unsigned long long starttime);

/* Re-read everything. now = mono() seconds, for the rates. Returns 0, or -1
 * when the process is gone or replaced (alive becomes 0; the last data is
 * kept for display). */
int procinfo_refresh(procinfo_t *pi, double now);

void procinfo_close(procinfo_t *pi);

/*
 * Cached cgroup of a process, for the CGROUP column: the v2 path or the
 * most specific v1 path, shortened to the last two components. "" when
 * unknown. Valid until the next cgroup_gc().
 */
const char *cgroup_get(int pid, unsigned long long starttime);
/*
 * Full cgroup path of the same cached entry (v2 path or the most specific
 * v1 path, with its leading '/'), "" when unknown. Same lifetime rules as
 * cgroup_get(). The cgroup view filter (view_set_cgroup with an absolute
 * path) matches against this, so a deep "/a/b/c" is really below "/a/b".
 */
const char *cgroup_get_full(int pid, unsigned long long starttime);
/*
 * Is the process in cgroup want or below it? An absolute path ("/a/b") is
 * compared with the full path, so "/a/b" matches "/a/b" and "/a/b/c" but
 * not "/a/bc"; "/" matches every known cgroup. A path without a leading
 * '/' is the short display form of cgroup_get() (what the cgroups panel
 * passes); it matches the same short form and also a full path that
 * contains it at component boundaries, so a child of a deep cgroup is
 * still below its group. An unknown cgroup never matches. Used by the
 * view filter and by the guard's cgroup: selector.
 */
int cgroup_match(int pid, unsigned long long starttime, const char *want);
/* Drop entries of processes not in procs (call once per frame, like
 * cmdline_gc). */
void cgroup_gc(const proc_t *procs, size_t n);
void cgroup_free(void);

#endif /* MTOP_PROCINFO_H */
