/*
 * ui.h - drawing and keyboard handling. Everything here reads a snapshot_t;
 * the only thing the UI can ask the rest of the program to do is refresh or
 * re-sort (returned as UI_REQ_* flags).
 */
#ifndef MTOP_UI_H
#define MTOP_UI_H

#include "snapshot.h"
#include "term.h"

/*
 * Below this size the UI shows "terminal too small (WxH)" instead of a
 * clipped frame: 7 header rows + 2 process rows + the status line, and
 * enough width for PID, USER and a bit of the rest.
 */
#define UI_MIN_COLS 40
#define UI_MIN_ROWS 10

/*
 * A screen area in cells, 0-based. Drawing code receives one of these
 * instead of assuming the whole screen; for now there is a single panel
 * that covers everything.
 */
typedef struct {
    int x, y, w, h;
} ui_rect_t;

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

/* New terminal size; a real change forces a full clear on the next frame. */
void ui_set_size(int cols, int rows);

/* Force a full clear and redraw on the next frame (after SIGCONT, ...). */
void ui_invalidate(void);

/*
 * Build the frame from the snapshot into a reusable buffer, then write it
 * with a single write() (looping only on partial writes). ui_render()
 * returns -1 if the terminal is gone.
 */
void ui_draw(const snapshot_t *s);
int ui_render(void);

/*
 * Append text to b using at most cols terminal columns. Escape sequences
 * (ESC [ ... final, ESC x) are copied whole and count as zero columns;
 * control bytes and invalid UTF-8 become '?'; a valid UTF-8 character is
 * never split and counts as 1 column (2 for common East Asian wide ranges,
 * 0 for combining marks). Returns the columns used. Callers must sanitize
 * untrusted text first if it must not carry escapes (put_row() does).
 */
int ui_put_clipped(term_buf_t *b, const char *text, int cols);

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
