/*
 * canvas.c - cell grid, text clipping, box-drawing junctions and the
 * row-diffing ANSI renderer.
 */
#include "canvas.h"

#include <stdlib.h>
#include <string.h>

#include "glyphs.h"

typedef struct {
    uint32_t cp;        /* code point; 0 = right half of a wide char */
    uint32_t fg, bg;
    uint8_t attr;
    uint8_t line;       /* LINE_* bits; 0 = not a box-drawing cell   */
} cell_t;

static cell_t *g_cells;
static uint64_t *g_hash;       /* per row, hash of the last emitted bytes */
static int g_w, g_h;
static int g_valid;            /* g_hash describes the screen            */

static const style_t PLAIN = { 0, 0, 0 };

int cv_resize(int w, int h)
{
    cell_t *c;
    uint64_t *hs;

    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (w == g_w && h == g_h && g_cells)
        return 0;
    c = realloc(g_cells, (size_t)w * (size_t)h * sizeof *c);
    if (!c)
        return -1;
    g_cells = c;
    hs = realloc(g_hash, (size_t)h * sizeof *hs);
    if (!hs)
        return -1;
    g_hash = hs;
    g_w = w;
    g_h = h;
    g_valid = 0;
    cv_clear();
    return 0;
}

void cv_free(void)
{
    free(g_cells);
    free(g_hash);
    g_cells = NULL;
    g_hash = NULL;
    g_w = g_h = 0;
}

int cv_width(void)  { return g_w; }
int cv_height(void) { return g_h; }

void cv_invalidate(void)
{
    g_valid = 0;
}

void cv_clear(void)
{
    size_t i, n = (size_t)g_w * (size_t)g_h;

    for (i = 0; i < n; i++) {
        g_cells[i].cp = ' ';
        g_cells[i].fg = g_cells[i].bg = 0;
        g_cells[i].attr = 0;
        g_cells[i].line = 0;
    }
}

static cell_t *at(int x, int y)
{
    if (x < 0 || y < 0 || x >= g_w || y >= g_h)
        return NULL;
    return &g_cells[(size_t)y * (size_t)g_w + (size_t)x];
}

static void set_cell(cell_t *c, uint32_t cp, style_t st, unsigned line)
{
    c->cp = cp;
    c->fg = st.fg;
    c->bg = st.bg;
    c->attr = st.attr;
    c->line = (uint8_t)line;
}

void cv_put(int x, int y, uint32_t cp, style_t st)
{
    cell_t *c = at(x, y);

    if (!c)
        return;
    /*
     * Never leave half of a wide character behind (an overlay box drawn
     * over a CJK name): the other half becomes a space. cp 0 is the right
     * half written by cv_text() itself.
     */
    if (cp != 0) {
        cell_t *n = at(x + 1, y);

        if (c->cp == 0 && x > 0)
            c[-1].cp = ' ';
        if (n && n->cp == 0)
            n->cp = ' ';
    }
    set_cell(c, cp, st, 0);
}

/* ------------------------------------------------------------------ */
/* text                                                                */
/* ------------------------------------------------------------------ */

/* Columns taken by a code point. Not full wcwidth(): just the common
 * zero-width marks and the big East Asian wide / emoji blocks. */
static int cp_width(uint32_t cp)
{
    static const uint32_t zero[][2] = {
        { 0x0300, 0x036F }, { 0x200B, 0x200F }, { 0xFE00, 0xFE0F },
    };
    static const uint32_t wide[][2] = {
        { 0x1100, 0x115F }, { 0x2E80, 0x303E }, { 0x3041, 0x33FF },
        { 0x3400, 0x4DBF }, { 0x4E00, 0x9FFF }, { 0xA000, 0xA4CF },
        { 0xAC00, 0xD7A3 }, { 0xF900, 0xFAFF }, { 0xFE30, 0xFE4F },
        { 0xFF00, 0xFF60 }, { 0xFFE0, 0xFFE6 }, { 0x1F300, 0x1F64F },
        { 0x1F900, 0x1F9FF }, { 0x20000, 0x3FFFD },
    };
    size_t i;

    for (i = 0; i < sizeof zero / sizeof zero[0]; i++)
        if (cp >= zero[i][0] && cp <= zero[i][1])
            return 0;
    for (i = 0; i < sizeof wide / sizeof wide[0]; i++)
        if (cp >= wide[i][0] && cp <= wide[i][1])
            return 2;
    return 1;
}

/* Decode one UTF-8 character. Returns its length in bytes, 0 if invalid. */
static int utf8_decode(const unsigned char *s, uint32_t *cp)
{
    uint32_t c = s[0], v;
    int len, i;

    if (c >= 0xC2 && c <= 0xDF)      { len = 2; v = c & 0x1F; }
    else if (c >= 0xE0 && c <= 0xEF) { len = 3; v = c & 0x0F; }
    else if (c >= 0xF0 && c <= 0xF4) { len = 4; v = c & 0x07; }
    else return 0;

    for (i = 1; i < len; i++) {
        if ((s[i] & 0xC0) != 0x80)
            return 0;
        v = (v << 6) | (s[i] & 0x3Fu);
    }
    if ((len == 3 && v < 0x800) || (len == 4 && v < 0x10000) ||
        v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF))
        return 0;
    *cp = v;
    return len;
}

/* Next displayable character of s: code point, width, bytes consumed. */
static size_t next_char(const unsigned char *s, uint32_t *cp, int *w)
{
    *w = 1;
    if (*s < 0x20 || *s == 0x7F) {
        *cp = '?';
        return 1;
    }
    if (*s < 0x80) {
        *cp = *s;
        return 1;
    }
    {
        int n = utf8_decode(s, cp);

        if (n == 0) {
            *cp = '?';
            return 1;
        }
        if (*cp < 0xA0 || glyphs_ascii()) {  /* C1 control / no UTF-8 */
            *cp = '?';
            return (size_t)n;
        }
        *w = cp_width(*cp);
        return (size_t)n;
    }
}

int cv_text(int x, int y, int maxw, const char *s, style_t st)
{
    const unsigned char *p = (const unsigned char *)s;
    int used = 0;

    if (y < 0 || y >= g_h)
        return 0;
    if (x + maxw > g_w)
        maxw = g_w - x;
    while (*p && used < maxw) {
        uint32_t cp;
        int w;

        p += next_char(p, &cp, &w);
        if (w == 0)
            continue;                   /* combining mark: dropped */
        if (used + w > maxw)
            break;
        cv_put(x + used, y, cp, st);
        if (w == 2)
            cv_put(x + used + 1, y, 0, st);
        used += w;
    }
    return used;
}

int cv_text_width(const char *s)
{
    const unsigned char *p = (const unsigned char *)s;
    int used = 0;

    while (*p) {
        uint32_t cp;
        int w;

        p += next_char(p, &cp, &w);
        used += w;
    }
    return used;
}

void cv_fill(rect_t r, uint32_t cp, style_t st)
{
    int x, y;

    for (y = r.y; y < r.y + r.h; y++)
        for (x = r.x; x < r.x + r.w; x++)
            cv_put(x, y, cp, st);
}

void cv_restyle(rect_t r, style_t st)
{
    int x, y;

    for (y = r.y; y < r.y + r.h; y++)
        for (x = r.x; x < r.x + r.w; x++) {
            cell_t *c = at(x, y);
            if (c) {
                c->fg = st.fg;
                c->bg = st.bg;
                c->attr = st.attr;
            }
        }
}

/* ------------------------------------------------------------------ */
/* lines and bars                                                      */
/* ------------------------------------------------------------------ */

void cv_hline(int x, int y, int w, style_t st)
{
    int i;

    for (i = 0; i < w; i++) {
        cell_t *c = at(x + i, y);
        if (c)
            set_cell(c, glyph_line(LINE_L | LINE_R), st, LINE_L | LINE_R);
    }
}

void cv_vline(int x, int y, int h, style_t st)
{
    int i;

    for (i = 0; i < h; i++) {
        cell_t *c = at(x, y + i);
        /* the top cell does not reach upwards: it becomes a T junction
         * with a title rule, or stays a plain line */
        unsigned bits = i == 0 ? LINE_D : LINE_U | LINE_D;
        if (c)
            set_cell(c, glyph_line(LINE_U | LINE_D), st, bits);
    }
}

/*
 * Two adjacent line cells are joined if either one points at the other;
 * towards a cell that is not a line, a cell keeps only its own bits.
 */
void cv_junctions(void)
{
    static const int dx[4] = { 0, 0, -1, 1 }, dy[4] = { -1, 1, 0, 0 };
    static const unsigned dir[4] = { LINE_U, LINE_D, LINE_L, LINE_R };
    static const unsigned opp[4] = { LINE_D, LINE_U, LINE_R, LINE_L };
    int x, y, k;

    for (y = 0; y < g_h; y++)
        for (x = 0; x < g_w; x++) {
            cell_t *c = at(x, y);
            unsigned bits = 0;

            if (!c->line)
                continue;
            for (k = 0; k < 4; k++) {
                cell_t *n = at(x + dx[k], y + dy[k]);

                if (n && n->line) {
                    if ((c->line & dir[k]) || (n->line & opp[k]))
                        bits |= dir[k];
                } else if (c->line & dir[k]) {
                    bits |= dir[k];
                }
            }
            /* a lone end keeps its straight shape */
            if (bits == LINE_D || bits == LINE_U)
                bits = LINE_U | LINE_D;
            if (bits == LINE_L || bits == LINE_R)
                bits = LINE_L | LINE_R;
            c->cp = glyph_line(bits);
        }
}

void cv_bar(int x, int y, int w, double frac, style_t st, int grad,
            const style_t *track)
{
    int i, total, full;
    int use_grad = grad && theme_gradients();
    style_t tr;

    /* with 8/16 colours the trough would be black: leave it out */
    if (track && !theme_gradients()) {
        tr = *track;
        tr.bg = COLOR_DEFAULT;
        track = &tr;
    }

    if (glyphs_ascii() && w >= 3) {
        style_t br = theme_style(ROLE_BORDER);

        cv_put(x, y, '[', br);
        cv_put(x + w - 1, y, ']', br);
        x++;
        w -= 2;
    }
    if (w <= 0)
        return;
    if (frac < 0.0 || frac != frac)
        frac = 0.0;
    if (frac > 1.0)
        frac = 1.0;
    total = (int)(frac * (double)w * 8.0 + 0.5);
    full = total / 8;

    for (i = 0; i < w; i++) {
        style_t cs = st;
        uint32_t cp = 0;

        if (use_grad)
            cs.fg = theme_gradient(w > 1 ? (double)i / (double)(w - 1) : 0.0);
        if (track)
            cs.bg = track->bg;
        if (i < full)
            cp = glyph_bar_full();
        else if (i == full)
            cp = glyph_bar_part(total % 8);
        if (cp)
            cv_put(x + i, y, cp, cs);
        else if (track)
            cv_put(x + i, y, ' ', *track);
    }
}

/* ------------------------------------------------------------------ */
/* rendering                                                           */
/* ------------------------------------------------------------------ */

static int same_style(const cell_t *c, style_t st)
{
    return c->fg == st.fg && c->bg == st.bg && c->attr == st.attr;
}

static int blank(const cell_t *c)
{
    return c->cp == ' ' && c->fg == 0 && c->bg == 0 && c->attr == 0;
}

static void put_utf8(term_buf_t *b, uint32_t cp)
{
    char u[4];
    size_t n;

    if (cp < 0x80) {
        u[0] = (char)cp; n = 1;
    } else if (cp < 0x800) {
        u[0] = (char)(0xC0 | (cp >> 6));
        u[1] = (char)(0x80 | (cp & 0x3F)); n = 2;
    } else if (cp < 0x10000) {
        u[0] = (char)(0xE0 | (cp >> 12));
        u[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        u[2] = (char)(0x80 | (cp & 0x3F)); n = 3;
    } else {
        u[0] = (char)(0xF0 | (cp >> 18));
        u[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        u[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        u[3] = (char)(0x80 | (cp & 0x3F)); n = 4;
    }
    term_buf_append(b, u, n);
}

static uint64_t fnv1a(const char *p, size_t n)
{
    uint64_t h = 1469598103934665603ULL;
    size_t i;

    for (i = 0; i < n; i++) {
        h ^= (unsigned char)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

void cv_render(term_buf_t *out)
{
    int x, y;

    for (y = 0; y < g_h; y++) {
        const cell_t *row = &g_cells[(size_t)y * (size_t)g_w];
        size_t start = out->len, body;
        style_t cur = PLAIN;
        int have_style = 0, last = g_w - 1;
        uint64_t h;

        term_buf_printf(out, "\x1b[%d;1H", y + 1);
        body = out->len;

        while (last >= 0 && blank(&row[last]))
            last--;
        for (x = 0; x <= last; x++) {
            const cell_t *c = &row[x];

            if (c->cp == 0)
                continue;           /* right half of a wide character */
            if (!have_style || !same_style(c, cur)) {
                cur.fg = c->fg;
                cur.bg = c->bg;
                cur.attr = c->attr;
                theme_sgr(out, cur);
                have_style = 1;
            }
            put_utf8(out, c->cp);
        }
        if (last < g_w - 1) {
            if (!have_style || !same_style(&row[last + 1], cur))
                term_buf_append(out, "\x1b[0m", 4);
            term_buf_append(out, "\x1b[K", 3);
        }

        h = fnv1a(out->data + body, out->len - body);
        if (g_valid && g_hash[y] == h)
            out->len = start;       /* unchanged: drop it */
        else
            g_hash[y] = h;
    }
    g_valid = 1;
}
