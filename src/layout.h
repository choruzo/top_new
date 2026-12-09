/*
 * layout.h - the split tree that places panels on the screen.
 *
 * Grammar (whitespace is free between tokens):
 *
 *   node  := split | panel
 *   split := ("vsplit" | "hsplit") "(" size "," node "," node ")"
 *   size  := INT "%" | INT | "auto"
 *   panel := "header" | "cpu" | "mem" | "topmem" [ ":watch" ] | "procs"
 *          | "watch" | "guard" [ ":auto" ] | "detail" | "disk" | "net"
 *          | "psi" | "temp" | "cgroups" | "graph" [ ":" METRIC ]
 *
 * METRIC is a history metric name (sysstats.h: cpu, mem, net.rx...); a
 * bare "graph" shows cpu. "topmem:watch" shows topmem while no process
 * is watched and watch otherwise (layout_auto_watch()). "guard:auto" as
 * the second child of a vsplit is a strip: no rows while there are no
 * rules, its comfortable height (at most 40%) otherwise; the split's size
 * is ignored (layout_auto_guard()). Elsewhere it is a plain guard panel. The whole expression may also be the name of a
 * preset (layout_presets()): "default" (the built-in layout), "server",
 * "laptop".
 *
 * vsplit stacks its two children top and bottom, hsplit puts them side by
 * side (with a one-column separator). The size is that of the first child
 * along the split: a percentage of the space, a fixed number of rows or
 * columns, or "auto" = the first child's comfortable size (at most half of
 * the space; in an hsplit "auto" is 50%). Sizes always give way to the
 * minimum of the other child when there is room for both; when there is
 * not, a panel folds to its title row.
 */
#ifndef MTOP_LAYOUT_H
#define MTOP_LAYOUT_H

#include <stddef.h>

#include "canvas.h"
#include "panel.h"
#include "snapshot.h"

#define LAYOUT_MAX_PANELS 32

/* The built-in layout. */
const char *layout_default(void);

/* Space-separated names of the preset layouts, for messages and help. */
const char *layout_presets(void);

/*
 * topmem:watch panels (the built-in layout has one) show `topmem` while
 * the watch list is empty and `watch` otherwise. ui.c calls this before
 * each layout pass; it does nothing when they already show the right
 * panel. Returns 1 if one switched.
 */
int layout_auto_watch(int on);

/* A watch panel is in the layout or can appear in the switchable slot. */
int layout_shows_watch(void);

/*
 * guard:auto strips (the built-in layout has one under the process list):
 * no rows while on is 0, their comfortable height (at most 40% of the
 * area) otherwise. ui.c turns them on while there are rules or a launched
 * test. Returns 1 if that changed what a strip shows.
 */
int layout_auto_guard(int on);

/* A guard panel is in the layout (the strip counts: it appears with the
 * first rule). */
int layout_shows_guard(void);

/*
 * Process detail. A layout with a 'detail' panel shows it there. Any
 * other layout gets one extra panel, the overlay, which is not in the
 * split tree: while open it borrows the rectangle of a host panel (a
 * process list), side by side with it when the host is at least
 * LAYOUT_SIDE_W columns wide, else covering it (the host keeps its state
 * but gets no area). The overlay is a normal panel otherwise: it counts in
 * layout_npanels(), takes the focus, the mouse and the keys.
 */
#define LAYOUT_SIDE_W 140

/* Index of the panel that shows the detail (the layout's own or the
 * overlay), or -1. */
int layout_detail_panel(void);
/* That panel is the overlay. */
int layout_detail_is_overlay(void);
/* Open the overlay over panel host, or close it with -1. */
void layout_detail_host(int host);
/* Host panel of the open overlay, or -1. */
int layout_detail_hosted(void);

/*
 * Parse expr ("" or NULL = default) and create its panels. On a syntax
 * error returns -1 and writes a message with the 1-based column, the
 * expression and a caret under the problem into err.
 */
int layout_parse(const char *expr, char *err, size_t errcap);

/* Compute every panel's rectangle inside area. */
void layout_compute(rect_t area, const snapshot_t *s);

/* Draw separators, title rules and panels. focus = panel index or -1. */
void layout_draw(const snapshot_t *s, int focus);

int layout_npanels(void);
panel_t *layout_panel(int i);

/* Index of the panel whose rectangle holds (x, y), or -1. */
int layout_panel_at(int x, int y);

/*
 * Phase 7: the layout as text and editing it (the setup screen).
 *
 * layout_to_string() writes the tree back in the grammar above, so that
 * parsing it gives the same tree (sizes, graph metrics and the :watch /
 * :auto arguments included; the detail overlay is not in the tree). The
 * built-in layout comes out exactly as its text. Returns -1 if it did not
 * fit in n bytes. layout_preset_name() is the preset whose text that is,
 * or NULL.
 */
int layout_to_string(char *buf, size_t n);
const char *layout_preset_name(void);

/* One node of the tree in preorder; node indices are preorder too. */
typedef struct {
    int node, depth;
    int split;                  /* 'v', 'h' or 0 for a panel           */
    int panel;                  /* panel index, -1 for a split         */
    char text[48];              /* "hsplit 50%", "graph:net.rx"...     */
} layout_item_t;

int layout_items(layout_item_t *out, int max);  /* returns the count  */
int layout_node_of_panel(int panel);            /* the overlay: host  */
int layout_node_panel(int node);                /* -1 for a split     */
rect_t layout_node_rect(int node);
int layout_node_vertical(int node);
int layout_node_child(int node, int second);    /* -1 for a panel */

/*
 * Edits. Each one writes the edited tree as text and parses it again;
 * panels that stay keep their state (selection, scroll, metric) and
 * layout_remap() gives the new index of an old panel (-1: gone) until
 * the next edit. leaf is a panel as in the grammar ("cpu",
 * "graph:net.rx"). They return the node to select afterwards (the new
 * panel, the changed one, the sibling that took the place of a removed
 * one, the swapped split) or -1 with a message, leaving the layout as it
 * was.
 */
int layout_edit_split(int node, int vertical, const char *leaf,
                      char *err, size_t errcap);
int layout_edit_replace(int node, const char *leaf, char *err, size_t errcap);
int layout_edit_remove(int node, char *err, size_t errcap);
int layout_edit_swap(int node, char *err, size_t errcap);
/* Another layout or preset; panels of the same kind keep their state. */
int layout_load(const char *expr, char *err, size_t errcap);
int layout_remap(int old);

/*
 * Sizes, changed in place (no parse). layout_split_step(): +/- one step
 * (5% or one row/column; auto becomes the percentage it gives now).
 * layout_split_set(): "40%", "12" or "auto". layout_split_size(): the
 * size as text. These return 1 / 0 or -1 with a message.
 *
 * layout_grow(): Alt+arrows on a panel - the nearest split above it that
 * runs across that direction moves one cell so the panel gets dx/dy
 * bigger (negative: smaller). Fixed sizes stay fixed, the rest become
 * percentages; minimums are kept. Returns 1 changed, 0 could not, -1 no
 * such split, with a message for the status line.
 *
 * layout_border_at(): the split whose border is at (x, y) (the separator
 * column of an hsplit, the first row of the second child of a vsplit),
 * or -1. layout_drag(): put that border at (x, y). Guard strips are not
 * resizable.
 */
int layout_split_step(int node, int delta);
int layout_split_set(int node, const char *text, char *err, size_t errcap);
int layout_split_size(int node, char *buf, size_t n);
int layout_grow(int panel, int dx, int dy, char *msg, size_t n);
int layout_border_at(int x, int y);
int layout_drag(int node, int x, int y);

#endif /* MTOP_LAYOUT_H */
