/*
 * ui.h - drawing and keyboard handling. Everything here reads a snapshot_t;
 * the only thing the UI can ask the rest of the program to do is refresh or
 * re-sort (returned as UI_REQ_* flags).
 */
#ifndef MTOP_UI_H
#define MTOP_UI_H

#include "snapshot.h"

enum {
    UI_REQ_NONE    = 0,
    UI_REQ_REFRESH = 1 << 0,   /* main should collect a new frame */
    UI_REQ_RESORT  = 1 << 1    /* main should re-sort the snapshot */
};

/*
 * batch != 0 means plain text: no ANSI cursor movement, no truncation to the
 * terminal width and no selection highlight. In interactive mode cols/rows
 * come from term_get_size().
 */
void ui_init(int batch, int cols, int rows);
void ui_set_size(int cols, int rows);

/* Build the frame buffer from the snapshot and write it out. */
void ui_draw(const snapshot_t *s);
void ui_render(void);

/* Keep g_sel_pid pointing at an existing process (UI-owned state). */
void ui_ensure_selection(const snapshot_t *s);

/*
 * Handle one key. delay may be adjusted by '+'/'-'. Returns UI_REQ_* flags.
 * Selection, pause, confirmation and the status message live here.
 */
int ui_handle_key(const snapshot_t *s, int key, double *delay);

/* Current sort key ('P', 'M', 'T', 'N'), owned by the UI. */
int ui_sort_key(void);
int ui_is_paused(void);

#endif /* MTOP_UI_H */
