/*
 * columns.h - the process table columns. Each column is a descriptor with
 * its title, width, alignment, hiding priority, the PROC_NEED_* data it
 * needs, a formatter and a comparator, so sorting by any column and
 * collecting only what is shown come for free.
 *
 * The active list (config_t.columns, in order) and the sort column are
 * global: every procs panel and the batch output share them.
 */
#ifndef MTOP_COLUMNS_H
#define MTOP_COLUMNS_H

#include <stddef.h>

#include "snapshot.h"

#define COL_MAX 24          /* active columns */

enum { ALIGN_LEFT = -1, ALIGN_RIGHT = 1 };

typedef struct {
    const char *id;         /* config name: "pid", "cpu"...             */
    const char *title;      /* header text: "PID", "%CPU"...            */
    int width;              /* cells; 0 = flexible (takes the rest)     */
    int align;              /* ALIGN_*                                  */
    int priority;           /* hidden first when high; 0 = never hidden */
    unsigned need;          /* PROC_NEED_* flags                        */
    int desc;               /* natural sort order is descending         */
    /* Write the cell text (plain, may be longer than width) and return
     * a ROLE_* colour for it. */
    int (*format)(const proc_t *p, char *buf, size_t n);
    proc_cmp_fn compare;    /* ascending order                          */
} column_t;

/* Minimum width of a flexible column before others get hidden: enough
 * for most process names (comm is up to 15 bytes), so under 80 columns
 * TIME+ and USER go before the command gets cut to a stub. */
#define COL_FLEX_MIN 12

/*
 * Parse a space- or comma-separated list of column ids ("" = default,
 * which leaves out shr so statm is not read). Returns 0, or -1 with a
 * message in err.
 */
int columns_configure(const char *spec, char *err, size_t errcap);

/* Set the sort column by id ("" = cpu); desc is CONFIG_AUTO for the
 * column's natural order. Returns 0, or -1 with a message. */
int columns_set_sort(const char *id, int desc, char *err, size_t errcap);

int columns_count(void);
const column_t *columns_get(int i);

/* Every known column, for help texts. */
const char *columns_known(void);

/* Union of the need flags of all active columns. */
unsigned columns_need_all(void);

/*
 * Pick the columns that fit in width cells (one space between columns).
 * Writes active-column indices into vis (in order) and returns how many.
 * The flexible column (command) gets whatever is left; lowest priority
 * columns are hidden first. *need gets the union of their need flags.
 */
int columns_fit(int width, int *vis, int maxvis, unsigned *need);

/* Sort state. */
const column_t *columns_sort_col(void);
int columns_sort_desc(void);
void columns_sort_toggle(void);                 /* I: invert          */
void columns_sort_step(int delta);              /* < / >: prev, next  */
int columns_sort_by_id(const char *id);         /* P/M/T/N shortcuts  */
void columns_apply_sort(snapshot_t *s);

/*
 * Format the active column vis[k] of p, padded/clipped to width (the
 * flexible column is not padded). Returns the ROLE_* for it.
 */
int column_cell(const column_t *c, const proc_t *p, char *buf, size_t n);

/*
 * Raw value of a column for --csv: no padding, no units, exact bytes and
 * one decimal for percentages. Writes buf and returns 1 when the value is
 * known, 0 when it is not (buf becomes "").
 */
int column_raw_value(const column_t *c, const proc_t *p, char *buf, size_t n);

/*
 * Phase 7 (the setup screen): every known column in table order, where a
 * column is in the active list (-1: not active), and the active list as a
 * columns_configure() spec ("pid user cpu command"), which is also what
 * columns = in mtoprc takes. columns_is_default(): the list is the
 * built-in one.
 */
int columns_table_count(void);
const column_t *columns_table_get(int i);
int columns_active_pos(const column_t *c);
const char *columns_spec(char *buf, size_t n);
int columns_is_default(void);

#endif /* MTOP_COLUMNS_H */
