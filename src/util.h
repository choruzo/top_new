/*
 * util.h - small shared helpers: monotonic clock, file reading, user cache,
 * system constants and the single entry point for building /proc paths.
 */
#ifndef MTOP_UTIL_H
#define MTOP_UTIL_H

#include <stddef.h>
#include <sys/types.h>

/* Longest path we build for /proc access, root included. */
#define MTOP_PATH_MAX 4096

/* Values obtained from sysconf() once at startup. */
typedef struct {
    long hz;          /* clock ticks per second (USER_HZ) */
    long page_size;   /* bytes per page */
    long ncpu;        /* online CPUs */
} sysconst_t;

void sysconst_init(void);
const sysconst_t *sysconst(void);

/* Seconds from CLOCK_MONOTONIC. */
double mono(void);

/* Read up to cap-1 bytes of path into buf, NUL-terminated. Returns bytes
 * read, or -1 on error. */
ssize_t slurp(const char *path, char *buf, size_t cap);

/* Same as slurp() but rel is relative to dirfd, so /proc files are opened
 * with openat() and no path is formatted per call. */
ssize_t slurp_at(int dirfd, const char *rel, char *buf, size_t cap);

/* Non-zero if s is non-empty and made only of digits. */
int is_all_digits(const char *s);

/* Cached uid -> name lookup; never returns NULL. */
/* Cached user name for uid (numeric if unknown). The pointer stays valid
 * until user_cache_free(), even across later calls. */
const char *user_of(uid_t uid);

/* Release the user-name cache (used before exiting). */
void user_cache_free(void);

/*
 * Resolve config_t.user to a uid once (name via getpwnam_r, or a decimal
 * uid). Returns 0 on success, -1 when the name does not exist or the number
 * is malformed/out of range. An empty string is not a valid user (-1).
 */
int user_lookup(const char *name_or_uid, uid_t *out);

/*
 * Base directory for all /proc access. It defaults to /proc and is
 * overridden by proc_root_set() (--proc-root) or, lazily, by the
 * MTOP_PROC_ROOT environment variable.
 */
void proc_root_set(const char *root);
const char *proc_root(void);

/* Build "<proc_root>/<fmt...>" into buf, e.g. proc_path(b, n, "%d/stat", pid).
 * Returns 0 on success, -1 if the result does not fit. */
int proc_path(char *buf, size_t cap, const char *fmt, ...);

/*
 * Open file descriptor for the proc root, kept open between frames and
 * reopened if proc_root_set() changes the root. Returns -1 on failure.
 * All per-process reads use it as the base for openat().
 */
int proc_root_fd(void);

/*
 * Non-zero when the root is really procfs. There the st_uid of a process
 * directory is the real uid of the process, which avoids reading the
 * expensive status file. Fixture trees live on a normal filesystem, so
 * there this is 0 and the uid comes from the Uid: line of status.
 */
int proc_root_is_procfs(void);

#endif /* MTOP_UTIL_H */
