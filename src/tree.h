/*
 * tree.h - process tree order over the current view (phase 3).
 *
 * tree_build() takes the view (already filtered and sorted) and produces a
 * depth-first order: each process is followed by its children, siblings keep
 * the view's sort order. A process whose parent is not in the view (filtered
 * out, gone, or ppid 0) is a root. Collapsed processes keep their row but
 * their descendants are left out. The row array only grows, so a steady
 * state does not allocate. No /proc access: only snapshot data.
 */
#ifndef MTOP_TREE_H
#define MTOP_TREE_H

#include <stddef.h>

#include "snapshot.h"

#define TREE_DEPTH_MAX 64   /* deeper levels are drawn at this depth */

typedef struct {
    size_t vidx;            /* index for view_get()                         */
    unsigned short depth;   /* 0 = root                                     */
    unsigned char last;     /* last child of its parent (or last root)     */
    unsigned char has_kids; /* has children in the view                    */
    unsigned char collapsed;/* children hidden by the user                 */
    /* bit d (d < depth) set: the ancestor at depth d+1 on this row's path
     * has more siblings below, so column d draws a vertical line. */
    unsigned long long cont;
} tree_row_t;

/* Rebuild from the view (call after view_build()). */
void tree_build(const snapshot_t *s);

size_t tree_count(void);
const tree_row_t *tree_row(size_t i);

/* Row of pid in the tree order, or -1 (also when hidden under a collapsed
 * ancestor). */
int tree_find_pid(const snapshot_t *s, int pid);

/* Collapse state, kept by (pid, starttime) so a recycled PID starts open.
 * Takes effect at the next tree_build(). */
void tree_set_collapsed(int pid, unsigned long long starttime, int on);
int tree_is_collapsed(int pid, unsigned long long starttime);
void tree_expand_all(void);

void tree_free(void);

#endif /* MTOP_TREE_H */
