/*
 * view.h - the filtered list of processes the UI shows: text filter on the
 * command (comm, plus the full command line in cmdline mode), user filter
 * and hiding kernel threads. The snapshot keeps every process; the view is
 * an index array over its sorted procs, rebuilt after every refresh, every
 * re-sort and every filter change. The batch output uses it too.
 *
 * The index array only grows (doubling), so a steady state does not
 * allocate. Matching is ASCII case-insensitive and uses a precomputed
 * Knuth-Morris-Pratt table, so each string is read once per build.
 */
#ifndef MTOP_VIEW_H
#define MTOP_VIEW_H

#include <stddef.h>
#include <sys/types.h>

#include "snapshot.h"

#define VIEW_TEXT_MAX 64        /* filter text, NUL included */

/* Text filter ("" = none). Longer text is cut to VIEW_TEXT_MAX - 1. */
void view_set_text(const char *text);
const char *view_text(void);

/* User filter. */
void view_set_user(int on, uid_t uid);
int view_user(uid_t *uid);      /* 1 and *uid if a user filter is set */

void view_set_hide_kthreads(int on);
int view_hide_kthreads(void);

/* Command column shows the full command line (and the filter uses it). */
void view_set_cmdline(int on);
int view_cmdline(void);

/* Only processes in the watch list (watch.h): mtop -p in batch mode and a
 * UI toggle. Phase 3. */
void view_set_only_watched(int on);
int view_only_watched(void);

/*
 * Phase 8: only processes in this cgroup or below it (path as cgroup_get()
 * returns it, e.g. "/system.slice/docker.service"; "" or NULL = no filter).
 * The caller must add PROC_NEED_CGROUP to its needs while it is set
 * (view_needs() reports it). Longer paths are cut to VIEW_CGROUP_MAX - 1.
 */
#define VIEW_CGROUP_MAX 256
void view_set_cgroup(const char *path);
const char *view_cgroup(void);  /* "" when off */
unsigned view_needs(void);      /* PROC_NEED_* the active filters need */

/* Any filter that can hide processes is active. */
int view_filtered(void);

/* Rebuild the index array from s. */
void view_build(const snapshot_t *s);

/* Number of processes in the view and the i-th one. */
size_t view_count(void);
const proc_t *view_get(const snapshot_t *s, size_t i);

/* Position of pid in the view, or -1. */
int view_find_pid(const snapshot_t *s, int pid);

/*
 * Text of the command column: comm, or in cmdline mode the command line,
 * "[comm]" for kernel threads and comm when there is no command line.
 * The result is buf or a string owned by cmdline.c (valid until the next
 * cmdline_gc()).
 */
const char *view_command(const proc_t *p, char *buf, size_t n);

void view_free(void);

#endif /* MTOP_VIEW_H */
