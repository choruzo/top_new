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

#endif /* MTOP_GLYPHS_H */
