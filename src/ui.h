/*
 * ui.h - drawing and keyboard handling. Everything here reads a snapshot_t;
 * the only things the UI can ask the rest of the program to do are refresh
 * or re-sort (returned as UI_REQ_* flags), and it tells main which data the
 * visible panels need (ui_needs()).
 *
 * The screen is a layout of panels (layout.h) over a cell grid (canvas.h)
 * plus a status line on the last row. Batch mode prints plain text instead.
 */
#ifndef MTOP_UI_H
#define MTOP_UI_H

#include <stddef.h>

#include "config.h"
#include "snapshot.h"
#include "term.h"

/* Below this size the UI shows "terminal too small (WxH)" instead of a
 * clipped frame. */
#define UI_MIN_COLS 40
#define UI_MIN_ROWS 10

enum {
    UI_REQ_NONE    = 0,
    UI_REQ_REFRESH = 1 << 0,   /* main should collect a new frame */
    UI_REQ_RESORT  = 1 << 1    /* main should call ui_resort()    */
};

/*
 * Apply the configuration: glyphs (cfg->ascii), colours (cfg->colors; none
 * in batch mode), columns, sort and layout. Must be called before
 * ui_init() and before the terminal is touched. Returns 0, or -1 with a
 * message (possibly several lines) in err.
 */
int ui_configure(const config_t *cfg, int batch, char *err, size_t errcap);

/* The --config FILE given (NULL = the default location): W saves there. */
void ui_set_config_file(const char *path);

/*
 * 1.1: a command-line setting that a profile switch at run time keeps
 * (config_set() key and value). main passes the ones that describe the
 * terminal: --colors, --ascii, --no-mouse. At most 4.
 */
void ui_keep_cli_setting(const char *key, const char *value);

/*
 * batch != 0 means plain text: no ANSI sequences, no truncation to the
 * terminal width and no selection. In interactive mode cols/rows come from
 * term_get_size().
 */
void ui_init(int batch, int cols, int rows);
void ui_free(void);

/* New terminal size; a real change forces a full redraw. */
void ui_set_size(int cols, int rows);

/* Force a full redraw on the next frame (after SIGCONT, ...). */
void ui_invalidate(void);

/* PROC_NEED_* flags for what is on screen now (batch: every column). */
unsigned ui_needs(void);

/* A new snapshot was collected: sort it and fix up selections. */
void ui_snapshot_ready(snapshot_t *s);

/* Re-sort after a UI_REQ_RESORT. */
void ui_resort(snapshot_t *s);

/*
 * Build the frame from the snapshot into a reusable buffer; ui_render()
 * writes it with a single write() (looping only on partial writes) and
 * returns -1 if the terminal is gone. Interactive frames only contain the
 * rows that changed.
 */
void ui_draw(const snapshot_t *s);
int ui_render(void);

/* Bytes of the last frame built by ui_draw() (for --bench-draw). */
size_t ui_frame_bytes(void);
/* The last frame itself (for tests): *n bytes, not NUL-terminated. */
const char *ui_frame_data(size_t *n);

/*
 * Handle one key (KEY_MOUSE: the event in term_mouse()). delay may be
 * adjusted by '+'/'-'. Returns UI_REQ_*.
 */
int ui_handle_key(const snapshot_t *s, int key, double *delay);

int ui_is_paused(void);

/*
 * Guard rules in the interactive loop. ui_guard_due() is the mono() time
 * the next guard tick is due (already passed when one is overdue), or 0
 * when there are no rules and no launched test to wait for. At that time
 * main calls ui_guard_tick(), which runs guard_tick(), shows new guard
 * events in the status line and the launched test's exit summary, and
 * returns 1 when the screen changed (an event, or what the guard panel
 * shows). Independent of the refresh delay and of the pause.
 */
double ui_guard_due(void);
int ui_guard_tick(double now);
/* A guard PSI trigger is ready: tick as soon as the loop comes back. */
void ui_guard_kick(void);

/*
 * Monotonic time at which the screen changes by itself (a status message
 * expires), or 0 if nothing is pending. Once reached, main redraws.
 */
double ui_redraw_due(void);

/*
 * Set the text filter and the command-line mode as the / and c keys would,
 * and rebuild the view if s is given (for --bench-draw).
 */
void ui_set_filter(const snapshot_t *s, const char *text, int cmdline);

/* Only the processes of a cgroup (and below; "" = all), as Enter in the
 * cgroups panel would, rebuilding the view if s is given. */
void ui_set_cgroup(const snapshot_t *s, const char *path);

/* Tree view on or off as the t key would, rebuilding if s is given (for
 * --bench-draw). */
void ui_set_tree(const snapshot_t *s, int on);

/* Open the detail of pid as Enter would, or close it with pid 0 (for
 * --bench-draw). */
void ui_set_detail(const snapshot_t *s, int pid);

#endif /* MTOP_UI_H */
