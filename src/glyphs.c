/*
 * glyphs.c - UTF-8 or ASCII glyph selection.
 */
#include "glyphs.h"

#include <ctype.h>
#include <stdlib.h>

#include "config.h"

static int g_ascii;

/* Case-insensitive search for "utf-8" / "utf8" in a locale name. */
static int names_utf8(const char *s)
{
    for (; *s; s++) {
        if (tolower((unsigned char)s[0]) == 'u' &&
            tolower((unsigned char)s[1]) == 't' &&
            tolower((unsigned char)s[2]) == 'f') {
            const char *t = s + 3;
            if (*t == '-' || *t == '_')
                t++;
            if (*t == '8')
                return 1;
        }
    }
    return 0;
}

void glyphs_init(int ascii_cfg)
{
    static const char *vars[] = { "LC_ALL", "LC_CTYPE", "LANG" };
    size_t i;

    if (ascii_cfg != CONFIG_AUTO) {
        g_ascii = ascii_cfg != CONFIG_OFF;
        return;
    }
    g_ascii = 1;
    for (i = 0; i < sizeof vars / sizeof vars[0]; i++) {
        const char *v = getenv(vars[i]);

        if (v && *v) {
            g_ascii = !names_utf8(v);
            return;
        }
    }
}

int glyphs_ascii(void)
{
    return g_ascii;
}

uint32_t glyph_line(unsigned bits)
{
    /* index: U=1 D=2 L=4 R=8 */
    static const uint32_t utf[16] = {
        ' ',    0x2502, 0x2502, 0x2502,     /*  -  U  D  UD  */
        0x2500, 0x2518, 0x2510, 0x2524,     /*  L  UL DL UDL */
        0x2500, 0x2514, 0x250C, 0x251C,     /*  R  UR DR UDR */
        0x2500, 0x2534, 0x252C, 0x253C,     /*  LR ULR DLR all */
    };
    static const uint32_t asc[16] = {
        ' ', '|', '|', '|',
        '-', '+', '+', '+',
        '-', '+', '+', '+',
        '-', '+', '+', '+',
    };

    bits &= 15u;
    return g_ascii ? asc[bits] : utf[bits];
}

uint32_t glyph_bar_full(void)
{
    return g_ascii ? '#' : 0x2588;
}

uint32_t glyph_bar_part(int eighths)
{
    if (eighths <= 0)
        return 0;
    if (eighths >= 8)
        return glyph_bar_full();
    if (g_ascii)
        return eighths >= 4 ? '|' : 0;
    return 0x2590 - (uint32_t)eighths;      /* U+258F one eighth .. U+2589 */
}

const char *glyph_arrow_down(void) { return g_ascii ? "v" : "\xe2\x96\xbc"; }
const char *glyph_arrow_up(void)   { return g_ascii ? "^" : "\xe2\x96\xb2"; }
const char *glyph_dot(void)        { return g_ascii ? "|" : "\xc2\xb7"; }
const char *glyph_check(void)      { return g_ascii ? "*" : "\xe2\x9c\x93"; }
const char *glyph_mark(void)       { return g_ascii ? "*" : "\xe2\x97\x8f"; } /* ● */
const char *glyph_watch(void)      { return g_ascii ? "w" : "\xe2\x97\x86"; } /* ◆ */
const char *glyph_ellipsis(void)   { return g_ascii ? "~" : "\xe2\x80\xa6"; } /* … */
const char *glyph_degree(void)     { return g_ascii ? "" : "\xc2\xb0"; }         /* ° */

const char *glyph_tree(int piece, int collapsed)
{
    static const char *const utf[4][2] = {
        { "\xe2\x94\x82  ", "\xe2\x94\x82  " },                 /* │   */
        { "   ", "   " },
        { "\xe2\x94\x9c\xe2\x94\x80 ", "\xe2\x94\x9c+ " },     /* ├─ ├+ */
        { "\xe2\x94\x94\xe2\x94\x80 ", "\xe2\x94\x94+ " },     /* └─ └+ */
    };
    static const char *const asc[4][2] = {
        { "|  ", "|  " }, { "   ", "   " }, { "|- ", "|+ " }, { "`- ", "`+ " },
    };

    if (piece < 0 || piece > 3)
        piece = TREE_GAP;
    collapsed = collapsed != 0;
    return g_ascii ? asc[piece][collapsed] : utf[piece][collapsed];
}

const char *glyph_tree_fold(void) { return "+ "; }

uint32_t glyph_spark(int level)
{
    static const char asc[] = " .:-=+*#";

    if (level <= 0)
        return ' ';
    if (level > 8)
        level = 8;
    if (g_ascii)
        return (uint32_t)asc[(level * 7 + 7) / 8];
    return 0x2580 + (uint32_t)level;            /* U+2581 .. U+2588 */
}
