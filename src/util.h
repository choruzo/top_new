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

/* Non-zero if s is non-empty and made only of digits. */
int is_all_digits(const char *s);

/* Cached uid -> name lookup; never returns NULL. */
const char *user_of(uid_t uid);

/* Release the user-name cache (used before exiting). */
void user_cache_free(void);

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

#endif /* MTOP_UTIL_H */
