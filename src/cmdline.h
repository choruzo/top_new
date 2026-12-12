/*
 * cmdline.h - full command lines (/proc/<pid>/cmdline), read on demand and
 * cached per (pid, starttime), so only the rows the UI shows (or filters on)
 * cost a read. Phase 2 contract.
 */
#ifndef MTOP_CMDLINE_H
#define MTOP_CMDLINE_H

#include <stddef.h>

#include "proc.h"

/*
 * Command line of the process, with NUL separators turned into spaces and
 * trailing separators removed. Returns NULL when there is none (kernel
 * threads, zombies, no permission, process gone): callers fall back to comm.
 * The string stays valid until the next cmdline_gc() or cmdline_free().
 * A process whose (pid, starttime) is already cached is not read again.
 */
const char *cmdline_get(int pid, unsigned long long starttime);

/* Turn raw /proc/<pid>/cmdline bytes (NUL separators, control bytes) into
 * printable text. Exposed for the fuzz/replay harnesses; returns the new
 * length including the NUL, or 0 when nothing is left. */
size_t cmdline_sanitize(char *s, size_t n);

/* Drop cached entries whose process is not in procs[0..n). Once per frame. */
void cmdline_gc(const proc_t *procs, size_t n);

void cmdline_free(void);

#endif /* MTOP_CMDLINE_H */
