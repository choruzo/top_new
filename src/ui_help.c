/*
 * ui_help.c - the help window, built from the key table in keys.c.
 *
 * Part of the user interface split out of ui.c; what the ui_*.c files
 * share is declared in ui_internal.h.
 */
#define _GNU_SOURCE

#include "ui_internal.h"

/* ------------------------------------------------------------------ */
/* help                                                                */
/* ------------------------------------------------------------------ */

enum { HL_BLANK, HL_HEAD, HL_ENTRY, HL_DIM };

typedef struct {
    int kind;
    const char *key, *text;
} hline_t;

#define HELP_MAX 256
static hline_t g_hl[HELP_MAX];
static int g_hcol[HELP_MAX], g_hrow[HELP_MAX];

static int help_add(int kind, const char *key, const char *text, int n)
{
    if (n < HELP_MAX)
        g_hl[n++] = (hline_t){ kind, key, text };
    return n;
}

/* The graph metric names for the help, wrapped at about 40 columns:
 * line `part` (0..2), "" past the end. Built once. */
static const char *help_metrics(int part)
{
    static char buf[3][64];
    static int built;
    int i, line = 0;

    if (!built) {
        built = 1;
        for (i = 0; i < hist_metrics(); i++) {
            size_t k = strlen(buf[line]), w = strlen(hist_name(i));

            if (k > 0 && k + 1 + w > 40 && line < 2)
                k = strlen(buf[++line]);
            if (k + 1 + w < sizeof buf[line])
                snprintf(buf[line] + k, sizeof buf[line] - k, "%s%s",
                         k ? " " : "", hist_name(i));
        }
    }
    return part >= 0 && part < 3 ? buf[part] : "";
}

/* Lines of the help: every documented binding by section, the mouse and
 * the layout words. */
static int help_build(void)
{
    size_t nt, i;
    const keybind_t *t = keys_table(&nt);
    const char *sec = NULL;
    int n = 0;

    for (i = 0; i < nt; i++) {
        if (!t[i].help || t[i].ctx == KCTX_HELP)
            continue;
        if (t[i].section != sec) {
            if (n)
                n = help_add(HL_BLANK, NULL, NULL, n);
            n = help_add(HL_HEAD, NULL, t[i].section, n);
            sec = t[i].section;
        }
        n = help_add(t[i].action == A_RESERVED ? HL_DIM : HL_ENTRY,
                     t[i].keyname, t[i].help, n);
    }
    n = help_add(HL_BLANK, NULL, NULL, n);
    n = help_add(HL_HEAD, NULL, "Mouse", n);
    if (term_mouse_on()) {
        n = help_add(HL_ENTRY, "click", "Select a row, focus a panel", n);
        n = help_add(HL_ENTRY, "double click", "Detail of the process", n);
        n = help_add(HL_ENTRY, "wheel", "Scroll the panel under the pointer (detail too)", n);
        n = help_add(HL_ENTRY, "header click", "Sort by that column (again: invert)", n);
        n = help_add(HL_ENTRY, "left edge", "Mark / unmark (while the mark column shows)", n);
        n = help_add(HL_ENTRY, "watch block", "Select that process in the list", n);
        n = help_add(HL_ENTRY, "guard panel", "Click selects a rule; wheel scrolls the log", n);
        n = help_add(HL_ENTRY, "bar / menus", "Click an item to run or choose it", n);
        n = help_add(HL_ENTRY, "drag a border", "Resize (separator, or title row below)", n);
        n = help_add(HL_ENTRY, "setup screen", "Click tabs, rows and panels; the wheel moves", n);
        n = help_add(HL_ENTRY, "Shift+drag", "Select text (most terminals)", n);
    } else {
        n = help_add(HL_DIM, "off", "--no-mouse, mouse = off or a basic TERM", n);
    }
    n = help_add(HL_BLANK, NULL, NULL, n);
    n = help_add(HL_HEAD, NULL, "Layout (--layout, layout = in mtoprc)", n);
    n = help_add(HL_ENTRY, "panels", "header cpu mem topmem procs watch guard", n);
    n = help_add(HL_ENTRY, "", "detail disk net psi temp cgroups graph gpu", n);
    n = help_add(HL_ENTRY, "graph:M", "History of metric M (graph alone: cpu)", n);
    n = help_add(HL_ENTRY, "topmem:watch", "topmem, watch while watching processes", n);
    n = help_add(HL_ENTRY, "guard:auto", "Guard strip only while there are rules", n);
    for (i = 0; i < 3 && help_metrics((int)i)[0]; i++)
        n = help_add(HL_ENTRY, i ? "" : "metrics", help_metrics((int)i), n);
    n = help_add(HL_ENTRY, "presets", "--layout default, server or laptop", n);
    n = help_add(HL_ENTRY, "themes", "theme = dark, light or high-contrast", n);
    return n;
}

/*
 * Column-major placement of n lines in columns of `rows` lines. A column
 * never starts with a blank line, and a section that fits in one column
 * is not split across two. Returns the columns used.
 */
static int help_place(int n, int rows)
{
    int i, col = 0, row = 0;

    for (i = 0; i < n; i++) {
        if (g_hl[i].kind == HL_HEAD && row > 0) {
            int len = 1;

            while (i + len < n && g_hl[i + len].kind != HL_BLANK &&
                   g_hl[i + len].kind != HL_HEAD)
                len++;
            if (row + len > rows && len <= rows)
                row = rows;             /* start it in the next column */
        }
        if (row >= rows) {
            col++;
            row = 0;
        }
        if (row == 0 && g_hl[i].kind == HL_BLANK && col > 0) {
            g_hcol[i] = -1;             /* skipped */
            continue;
        }
        g_hcol[i] = col;
        g_hrow[i] = row++;
    }
    return col + 1;
}

void draw_help(void)
{
    int n = help_build(), i, kw = 0, tw = 0, cw, iw, ncols, rows, maxrows;
    int vis, w, h;
    rect_t box;

    for (i = 0; i < n; i++) {
        if (g_hl[i].key && cv_text_width(g_hl[i].key) > kw)
            kw = cv_text_width(g_hl[i].key);
        if (g_hl[i].text && cv_text_width(g_hl[i].text) > tw)
            tw = cv_text_width(g_hl[i].text);
    }
    cw = kw + 2 + tw;
    iw = g_cols - 4;                    /* border and one space each side */
    maxrows = g_rows - 1 - 2;
    if (iw < 10 || maxrows < 1)
        return;
    ncols = (iw + 3) / (cw + 3);
    if (ncols < 1)
        ncols = 1;
    if (cw > iw)
        cw = iw;

    /* fewest columns that show everything; else as many columns as fit,
     * scrolling together */
    rows = n;
    if (ncols > 1) {
        int c, ok = 0, r = n;

        for (c = 2; c <= ncols && !ok; c++) {
            r = (n + c - 1) / c;
            while (help_place(n, r) > c)
                r++;
            if (r <= maxrows) {
                ncols = c;
                ok = 1;
            }
        }
        rows = r;
    }
    if (ncols == 1)
        rows = n;
    help_place(n, rows);

    vis = rows < maxrows ? rows : maxrows;
    g_help_total = rows;
    g_help_rows = vis;
    if (g_help_scroll > rows - vis)
        g_help_scroll = rows - vis;
    if (g_help_scroll < 0)
        g_help_scroll = 0;

    w = ncols * cw + (ncols - 1) * 3 + 4;
    if (w > g_cols)
        w = g_cols;
    h = vis + 2;
    box = (rect_t){ (g_cols - w) / 2, (g_rows - 1 - h) / 2, w, h };
    if (box.y < 0)
        box.y = 0;
    draw_box(box, "Help");

    for (i = 0; i < n; i++) {
        int x, y;
        const hline_t *l = &g_hl[i];

        if (g_hcol[i] < 0 || l->kind == HL_BLANK)
            continue;
        y = g_hrow[i] - g_help_scroll;
        if (y < 0 || y >= vis)
            continue;
        y += box.y + 1;
        x = box.x + 2 + g_hcol[i] * (cw + 3);
        if (l->kind == HL_HEAD) {
            cv_text(x, y, cw, l->text, theme_style(ROLE_LABEL));
            continue;
        }
        cv_text(x, y, kw, l->key, theme_style(l->kind == HL_DIM ? ROLE_DIM
                                                               : ROLE_VALUE));
        if (cw > kw + 2)
            cv_text(x + kw + 2, y, cw - kw - 2, l->text,
                    theme_style(l->kind == HL_DIM ? ROLE_DIM : ROLE_DEFAULT));
    }
    if (rows > vis) {
        char pos[48];
        int pw;

        snprintf(pos, sizeof pos, " %d-%d/%d ", g_help_scroll + 1,
                 g_help_scroll + vis, rows);
        pw = cv_text_width(pos);
        cv_text(box.x + box.w - 2 - pw, box.y + box.h - 1, pw, pos,
                theme_style(ROLE_BORDER_FOCUS));
    }
}

void help_scroll(int delta)
{
    g_help_scroll += delta;
    if (g_help_scroll > g_help_total - g_help_rows)
        g_help_scroll = g_help_total - g_help_rows;
    if (g_help_scroll < 0)
        g_help_scroll = 0;
}
