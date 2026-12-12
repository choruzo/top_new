/*
 * canvas.h - the cell grid every panel draws into, and the diffing renderer
 * that turns it into ANSI output.
 *
 * A frame is drawn into the grid from scratch; cv_render() serializes each
 * row and only emits the rows whose bytes differ from the previous frame
 * (compared by a 64-bit hash, so the previous frame is not kept in memory).
 * The grid is only reallocated when the terminal size changes.
 */
#ifndef MTOP_CANVAS_H
#define MTOP_CANVAS_H

#include <stdint.h>

#include "term.h"
#include "theme.h"

/* A screen area in cells, 0-based. */
typedef struct {
    int x, y, w, h;
} rect_t;

/* Resize the grid (and invalidate). Returns -1 if memory is short. */
int cv_resize(int w, int h);
void cv_free(void);
int cv_width(void);
int cv_height(void);

/* Fill everything with default-style spaces. */
void cv_clear(void);

/* The next cv_render() rewrites every row. */
void cv_invalidate(void);

/* One cell; out-of-range coordinates are ignored. */
void cv_put(int x, int y, uint32_t cp, style_t st);

/*
 * Text at (x, y) using at most maxw columns, clipped at the right edge.
 * Control characters and invalid UTF-8 become '?'; in ASCII mode every
 * non-ASCII character does too. Escape sequences are never interpreted, so
 * untrusted text (process names) is safe here. Returns columns used.
 */
int cv_text(int x, int y, int maxw, const char *s, style_t st);

/* Columns s would take (same rules as cv_text, no clipping). */
int cv_text_width(const char *s);
/* The same for the first n bytes of s (n on a character boundary). */
int cv_text_width_n(const char *s, size_t n);

/* Length in bytes of the valid UTF-8 character at s (1 for ASCII), 0 if
 * s starts with an invalid or truncated sequence or is empty. */
int cv_utf8_len(const char *s);

/* Fill a rectangle with cp. */
void cv_fill(rect_t r, uint32_t cp, style_t st);

/* Change the style of every cell in a rectangle, keeping the characters. */
void cv_restyle(rect_t r, style_t st);

/* Box-drawing lines. Junctions are resolved by cv_junctions(). */
void cv_hline(int x, int y, int w, style_t st);
void cv_vline(int x, int y, int h, style_t st);
void cv_junctions(void);

/*
 * A horizontal bar of width w filled to frac (0..1), with eighth-cell
 * resolution in UTF-8. If grad is set and the theme has gradients, each
 * cell is coloured by its position; otherwise every cell uses st. The empty
 * part uses *track (usually a background colour); with track NULL the empty
 * cells are left alone, which is how stacked bars are drawn (longest
 * first). In ASCII mode the bar is framed with [ ] so its extent shows
 * without colour.
 */
void cv_bar(int x, int y, int w, double frac, style_t st, int grad,
            const style_t *track);

/* Append the changed rows (or all after cv_invalidate()) to out. */
void cv_render(term_buf_t *out);

#endif /* MTOP_CANVAS_H */
