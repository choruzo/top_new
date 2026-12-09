/*
 * glyphs.h - the one place that knows which characters are drawn: UTF-8
 * box drawing and eighth-block bars, or a plain ASCII fallback for
 * terminals and locales without UTF-8.
 */
#ifndef MTOP_GLYPHS_H
#define MTOP_GLYPHS_H

#include <stdint.h>

/* Connection bits of a box-drawing cell (see canvas.c). */
#define LINE_U 1u
#define LINE_D 2u
#define LINE_L 4u
#define LINE_R 8u

/*
 * ascii_cfg is config_t.ascii: CONFIG_AUTO looks at the first non-empty of
 * LC_ALL, LC_CTYPE and LANG and uses UTF-8 only if it names UTF-8.
 */
void glyphs_init(int ascii_cfg);
int glyphs_ascii(void);

/* Box-drawing glyph for a set of LINE_* bits (0 gives a space). */
uint32_t glyph_line(unsigned bits);

/* Bar cells: a full cell and a partial one with n/8 filled (1..7). A
 * partial glyph of 0 means "draw nothing" (ASCII below one half). */
uint32_t glyph_bar_full(void);
uint32_t glyph_bar_part(int eighths);

/* Short UTF-8 strings used in text. */
const char *glyph_arrow_down(void);
const char *glyph_arrow_up(void);
const char *glyph_dot(void);       /* separator between status items */
const char *glyph_check(void);     /* current item in a menu */
const char *glyph_mark(void);      /* marked process (Space)  */
const char *glyph_watch(void);     /* watched process (w)     */
const char *glyph_ellipsis(void);  /* text cut short: "…" or "~" */
const char *glyph_degree(void);    /* before C in temperatures: "°" or "" */

/* Tree prefix pieces, each 3 cells wide: a vertical line, a gap, a branch
 * to a middle child, a branch to the last child. A collapsed node shows
 * glyph_tree_fold() in place of the horizontal stroke ("├+ "). */
enum { TREE_VERT, TREE_GAP, TREE_TEE, TREE_ELL };
const char *glyph_tree(int piece, int collapsed);
const char *glyph_tree_fold(void); /* collapsed root: "+ " */

/* Sparkline cell for level 0..8 of 8 (0 = blank). ASCII has fewer
 * steps: " .:-=+*#". */
uint32_t glyph_spark(int level);

#endif /* MTOP_GLYPHS_H */
