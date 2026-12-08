/*
 * util.h - small shared helpers: monotonic clock, file reading, user cache,
 * system constants and the single entry point for building /proc paths.
 */
#ifndef MTOP_UTIL_H
#define MTOP_UTIL_H

#include <stddef.h>
#include <sys/types.h>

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

/*
 * All /proc access goes through these two helpers so a future --proc-root
 * only has to change one place. proc_root() currently returns "/proc".
 */
const char *proc_root(void);

/* Build "<proc_root>/<fmt...>" into buf, e.g. proc_path(b, n, "%d/stat", pid).
 * Returns 0 on success, -1 if the result does not fit. */
int proc_path(char *buf, size_t cap, const char *fmt, ...);

#endif /* MTOP_UTIL_H */
