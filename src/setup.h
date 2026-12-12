/*
 * setup.h - the setup screen (S, F2): a pane on the left with four tabs
 * (Layout, Columns, Colors, General) and the real layout, live, on the
 * right. Every change applies at once; W saves (ui_save_config()).
 *
 * ui.c owns the frame, the bottom bar, the mouse routing and saving;
 * setup.c owns the pane: its tabs, lists, choosers and keys.
 */
#ifndef MTOP_SETUP_H
#define MTOP_SETUP_H

#include <stddef.h>

#include "canvas.h"
#include "snapshot.h"
#include "term.h"

/* Narrowest pane; below pane + 1 + UI_MIN_COLS the pane takes the whole
 * screen and the live layout is not shown. */
#define SETUP_PANE_MIN 34

void setup_open(void);
void setup_close(void);
int setup_is_open(void);

/* Width of the pane for a screen this wide (the whole width when the
 * layout would not fit next to it). */
int setup_pane_w(int cols);

/* Draw the pane in pane; area is where the layout was drawn (w = 0: not
 * shown), for highlighting the selected node. */
void setup_draw(const snapshot_t *s, rect_t pane, rect_t area);

/* A key while the screen is open: UI_REQ_* flags. */
int setup_key(const snapshot_t *s, int key, double *delay);

/* A mouse press or wheel inside the pane: UI_REQ_* flags. */
int setup_mouse(const snapshot_t *s, const term_mouse_t *m, double *delay);

/* A click on panel i of the live layout: select it in the Layout tab. */
void setup_pick_panel(int panel);

/* Key context of the open tab (KCTX_SETUP_*) for the bottom bar. */
int setup_ctx(void);

/* ------------------------------------------------------------------ */
/* services ui.c gives the setup screen                                */
/* ------------------------------------------------------------------ */

/* The layout was edited (panels may have new indices): fix the focus
 * and the detail overlay. */
void ui_layout_edited(void);

/* W: write the settings that changed into mtoprc; the outcome goes to
 * the status line. */
void ui_save_config(void);

/*
 * 1.1: profiles (profile.h). ui_profile_switch() applies a profile at run
 * time ("" = none: mtoprc alone): the look changes, guard rules never do;
 * returns UI_REQ_* flags. ui_profile_ask_save() writes the current
 * settings into a profile (asking first when it exists) and
 * ui_profile_ask_delete() deletes one after a y/N on the status line.
 * setup_profiles_changed() tells the Profiles tab to read the list again.
 */
int ui_profile_switch(const snapshot_t *s, const char *name, double *delay);
void ui_profile_ask_save(const char *name);
void ui_profile_ask_delete(const char *name);
void setup_profiles_changed(void);

/* General tab options. */
enum { OPT_DELAY, OPT_TREE, OPT_CMDLINE, OPT_KTHREADS, OPT_THREADS,
       OPT_MOUSE, OPT_ASCII, OPT_COUNT };
const char *ui_option_label(int opt);
const char *ui_option_value(int opt, char *buf, size_t n);
/* Toggle (dir 0) or step (-1 / +1, the delay). Returns UI_REQ_*. */
int ui_option_change(const snapshot_t *s, int opt, int dir, double *delay);

#endif /* MTOP_SETUP_H */
