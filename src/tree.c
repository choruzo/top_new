/*
 * tree.c - process tree order. Phase 3 contract stub: a flat list in view
 * order, depth 0. The data side replaces it.
 */
#include <stdlib.h>

#include "tree.h"
#include "view.h"

static tree_row_t *rows;
static size_t nrows, cap;

void tree_build(const snapshot_t *s)
{
    size_t i, n = view_count();

    (void)s;
    if (n > cap) {
        tree_row_t *r = realloc(rows, n * sizeof *r);
        if (!r) { nrows = 0; return; }
        rows = r;
        cap = n;
    }
    for (i = 0; i < n; i++) {
        rows[i].vidx = i;
        rows[i].depth = 0;
        rows[i].last = (i + 1 == n);
        rows[i].has_kids = 0;
        rows[i].collapsed = 0;
        rows[i].cont = 0;
    }
    nrows = n;
}

size_t tree_count(void) { return nrows; }
const tree_row_t *tree_row(size_t i) { return i < nrows ? &rows[i] : NULL; }

int tree_find_pid(const snapshot_t *s, int pid)
{
    size_t i;

    for (i = 0; i < nrows; i++)
        if (view_get(s, rows[i].vidx)->pid == pid)
            return (int)i;
    return -1;
}

void tree_set_collapsed(int pid, unsigned long long st, int on)
{
    (void)pid; (void)st; (void)on;
}

int tree_is_collapsed(int pid, unsigned long long st)
{
    (void)pid; (void)st;
    return 0;
}

void tree_expand_all(void) {}

void tree_free(void)
{
    free(rows);
    rows = NULL;
    nrows = cap = 0;
}
