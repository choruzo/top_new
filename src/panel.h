/*
 * panel.h - the common interface of everything that draws. A panel is a
 * leaf of the layout tree; the layout gives it a rectangle, draws its title
 * rule and, if the rectangle is big enough, calls draw() with the area under
 * the title.
 */
#ifndef MTOP_PANEL_H
#define MTOP_PANEL_H

#include <stddef.h>

#include "canvas.h"
#include "columns.h"
#include "snapshot.h"
#include "term.h"

typedef struct panel panel_t;

typedef struct {
    const char *name;       /* layout name: "cpu", "procs"...            */
    const char *title;      /* shown in the title rule                   */
    int focusable;
    int titled;             /* has a title rule on its first row         */
    int min_w, min_h;       /* below this it folds to its title row      */

    /* Comfortable height (title included) for a width; NULL = min_h. */
    int (*pref_h)(panel_t *p, const snapshot_t *s, int w);
    /* PROC_NEED_* flags for what it shows now; NULL = none. */
    unsigned (*needs)(panel_t *p);
    /* Draw into r (the area under the title). */
    void (*draw)(panel_t *p, const snapshot_t *s, rect_t r, int focused);
    /* Text for the right end of the title rule; NULL = none. */
    void (*info)(panel_t *p, const snapshot_t *s, char *buf, size_t n);
    /* Handle a key while focused: UI_REQ_* flags, or -1 if not handled. */
    int (*key)(panel_t *p, const snapshot_t *s, int key);
    /* A new snapshot arrived (keep selections valid); NULL = nothing. */
    void (*refreshed)(panel_t *p, const snapshot_t *s);
    /* Mouse press or wheel inside the panel (title row included):
     * UI_REQ_* flags; NULL = ignored. */
    int (*mouse)(panel_t *p, const snapshot_t *s, const term_mouse_t *m);
} panel_ops_t;

struct panel {
    const panel_ops_t *ops;
    rect_t rect;            /* whole area, title row included            */
    int folded;             /* last draw only had room for the title     */

    /* state used by some panel kinds */
    int sel_pid;            /* procs: selected process                   */
    int scroll;             /* procs: first visible row                  */
    int page;               /* procs: visible rows                       */
    int nvis;               /* procs: visible columns                    */
    int vis[COL_MAX];
    int colx[COL_MAX];      /* procs: x and width of each visible column */
    int colw[COL_MAX];
    int hdr_y;              /* procs: column header row (-1 = none)      */
    int hidden;             /* cpu: cores that did not fit              */
};

/* Look up a panel kind by name (len bytes). NULL if unknown. */
const panel_ops_t *panel_find(const char *name, size_t len);

/* Space-separated list of the panel names, for error messages. */
const char *panel_names(void);

/* Panel kinds (panel_*.c). */
extern const panel_ops_t PANEL_HEADER, PANEL_CPU, PANEL_MEM, PANEL_TOPMEM,
                         PANEL_PROCS;

/* Services the UI gives panels (ui.c). */
void ui_message(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void ui_ask_kill(int pid, unsigned long long starttime, const char *comm);

#endif /* MTOP_PANEL_H */
