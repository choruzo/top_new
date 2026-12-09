/*
 * layout.h - the split tree that places panels on the screen.
 *
 * Grammar (whitespace is free between tokens):
 *
 *   node  := split | panel
 *   split := ("vsplit" | "hsplit") "(" size "," node "," node ")"
 *   size  := INT "%" | INT | "auto"
 *   panel := "header" | "cpu" | "mem" | "topmem" | "procs" | "watch"
 *          | "guard" | "detail" | "disk" | "net" | "psi" | "temp"
 *          | "cgroups" | "graph" [ ":" METRIC ]
 *
 * METRIC is a history metric name (sysstats.h: cpu, mem, net.rx...); a
 * bare "graph" shows cpu. The whole expression may also be the name of a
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
 * The built-in layout has one switchable slot: it shows `topmem` while the
 * watch list is empty and `watch` otherwise. ui.c calls this before each
 * layout pass; it does nothing for a layout the user wrote, and nothing
 * when the slot already shows the right panel. Returns 1 if it switched.
 */
int layout_auto_watch(int on);

/* A watch panel is in the layout or can appear in the switchable slot. */
int layout_shows_watch(void);

/*
 * The built-in layout also has a guard strip under the process list: no
 * rows while on is 0, its comfortable height (at most 40% of the area)
 * otherwise. ui.c turns it on while there are rules or a launched test.
 * Nothing for a layout the user wrote. Returns 1 if it switched.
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

#endif /* MTOP_LAYOUT_H */
