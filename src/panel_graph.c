/*
 * panel_graph.c - the graph panel: the history of one metric (sysstats.h,
 * hist_*) as a filled area over the whole panel. The metric comes from the
 * layout ("graph:net.rx", see layout.h); with the panel focused, [ ] or
 * Left / Right switch to the previous / next metric.
 *
 * One column per sample, newest on the right; each column is filled from
 * the bottom with eighth blocks (U+2581..U+2588), so a panel h rows high
 * has 8h levels. ASCII uses '#' for full cells and " .:-=+*#" for the top
 * one. The y axis is labelled with the scale (top) and 0 (bottom), and the
 * middle when there is room. Nothing is allocated.
 */
#include <stdio.h>
#include <string.h>

#include "format.h"
#include "glyphs.h"
#include "panel.h"
#include "sysstats.h"
#include "theme.h"
#include "ui.h"

void graph_attach(panel_t *p, int id)
{
    if (p->metric >= 0)
        hist_disable(p->metric);
    p->metric = id >= 0 && id < hist_metrics() ? id : -1;
    if (p->metric >= 0) {
        hist_enable(p->metric);
        snprintf(p->title, sizeof p->title, "Graph: %s", hist_name(p->metric));
    } else {
        snprintf(p->title, sizeof p->title, "Graph");
    }
}

/* Memory and swap use: drawn on a fixed 0..100 scale (their level is
 * what matters). CPU is not: an idle machine at 1-3% would be a flat line
 * at the bottom, so it scales like PSI, with a 10% floor and the colour
 * still on the absolute value. */
static int fixed_pct(int id)
{
    const char *n = hist_name(id);

    return strcmp(n, "mem") == 0 || strcmp(n, "swap") == 0;
}

static int is_rate(int id)
{
    return strcmp(hist_unit(id), "B/s") == 0;
}

/* Smallest 1, 2 or 5 times a power of ten that is >= x (x > 0). */
static double nice_ceil(double x)
{
    double p = 1.0;

    while (p * 10.0 <= x)
        p *= 10.0;
    while (p > x && p > 1e-6)
        p /= 10.0;
    if (x <= p)
        return p;
    if (x <= 2.0 * p)
        return 2.0 * p;
    if (x <= 5.0 * p)
        return 5.0 * p;
    return 10.0 * p;
}

/* Top of the y axis for the largest visible value. */
static double scale_top(int id, double top)
{
    const char *u = hist_unit(id);

    if (fixed_pct(id))
        return 100.0;
    if (is_rate(id)) {
        /* nice in the unit fmt_rate() will print: 2M, not 1.9M */
        double unit = 1.0;

        if (top < 1024.0)
            top = 1024.0;
        while (top / unit >= 1000.0 && unit < 1099511627776.0)
            unit *= 1024.0;
        return nice_ceil(top / unit) * unit;
    }
    if (strcmp(u, "%") == 0) {          /* cpu, PSI: small values matter */
        double floor_ = strcmp(hist_name(id), "cpu") == 0 ? 10.0 : 1.0;

        top = nice_ceil(top < floor_ ? floor_ : top);
        return top > 100.0 ? 100.0 : top;
    }
    if (strcmp(u, "C") == 0) {
        top = top < 50.0 ? 50.0 : top;
        return ((int)(top + 9.999) / 10) * 10.0;
    }
    return nice_ceil(top < 1.0 ? 1.0 : top);
}

/* A value with its unit, short: "45%", "1.2M/s" (axis: no "/s"), "62°C". */
static void fmt_value(char *b, size_t n, int id, double v, int axis)
{
    const char *u = hist_unit(id);

    if (v < 0.0) {
        snprintf(b, n, "-");
    } else if (is_rate(id)) {
        char r[16];

        fmt_rate(r, sizeof r, v);
        snprintf(b, n, "%s%s", r, axis ? "" : "/s");
    } else if (strcmp(u, "%") == 0) {
        snprintf(b, n, v < 9.95 && !axis ? "%.1f%%" : "%.0f%%", v);
    } else if (strcmp(u, "C") == 0) {
        snprintf(b, n, "%.0f%sC", v, glyph_degree());
    } else if (v < 9.995) {
        snprintf(b, n, axis && v == (int)v ? "%.0f%s" : "%.2f%s", v, u);
    } else {
        snprintf(b, n, "%.0f%s", v, u);
    }
}

static int graph_pref_h(panel_t *p, const snapshot_t *s, int w)
{
    (void)p; (void)s; (void)w;
    return 7;
}

/* Colour of cell row j (0 = bottom) of rows: % metrics go green to red
 * with the height on the absolute scale, the others use one colour. */
static style_t cell_style(int id, int j, int rows, double top)
{
    style_t st = theme_style(ROLE_GRAPH);

    if (strcmp(hist_unit(id), "%") == 0) {
        double pct = (j + 0.5) / rows * top;

        if (theme_gradients())
            return theme_with_fg(theme_style(ROLE_CPU_LOW),
                                 theme_gradient(pct / 100.0));
        return theme_style(theme_level_role(pct));
    }
    return st;
}

static void graph_draw(panel_t *p, const snapshot_t *s, rect_t r, int focused)
{
    int id = p->metric, n, k, c, j, lw, pw, rows = r.h, ncol, k0;
    double top = 0.0, scale;
    char lt[16], lm[16];
    style_t dim = theme_style(ROLE_DIM);

    (void)s; (void)focused;
    if (id < 0) {
        cv_text(r.x, r.y, r.w, "no metric", dim);
        return;
    }
    n = hist_count(id);
    if (n <= 0) {
        char buf[64];

        snprintf(buf, sizeof buf, "%s: collecting%s", hist_name(id),
                 glyph_ellipsis());
        cv_text(r.x, r.y, r.w, buf, dim);
        return;
    }

    /* the scale depends on the visible samples, which depend on the axis
     * width: take the samples a 6-column axis would leave visible */
    {
        int i;

        ncol = r.w - 7 < n ? r.w - 7 : n;
        if (ncol < 1)
            ncol = 1;
        for (i = n - ncol; i < n; i++) {
            double v = hist_value(id, i);
            if (v > top)
                top = v;
        }
    }
    scale = scale_top(id, top);
    fmt_value(lt, sizeof lt, id, scale, 1);
    fmt_value(lm, sizeof lm, id, scale / 2.0, 1);
    /* y axis labels, only if they leave a usable plot */
    lw = cv_text_width(lt);
    if (cv_text_width(lm) > lw)
        lw = cv_text_width(lm);
    if (r.w - lw - 1 >= 8) {
        pw = r.w - lw - 1;
    } else {
        lw = 0;
        pw = r.w;
    }

    ncol = pw < n ? pw : n;
    k0 = n - ncol;
    for (c = 0; c < ncol; c++) {
        double v;
        int e, full, part, x;

        k = k0 + c;
        v = hist_value(id, k);
        if (v < 0.0)
            continue;                           /* no sample */
        x = r.x + r.w - ncol + c;
        e = (int)(v / scale * rows * 8 + 0.5);
        if (e > rows * 8)
            e = rows * 8;
        if (e == 0)
            e = 1;                              /* a visible baseline */
        full = e / 8;
        part = e % 8;
        for (j = 0; j < full; j++)
            cv_put(x, r.y + rows - 1 - j, glyph_spark(8),
                   cell_style(id, j, rows, scale));
        if (part && full < rows)
            cv_put(x, r.y + rows - 1 - full, glyph_spark(part),
                   v <= 0.0 ? dim : cell_style(id, full, rows, scale));
    }

    if (lw > 0) {
        uint32_t axis = glyph_line(LINE_U | LINE_D);
        int y;

        for (y = r.y; y < r.y + rows; y++)
            cv_put(r.x + lw, y, axis, theme_style(ROLE_BORDER));
        cv_text(r.x + lw - cv_text_width(lt), r.y, lw, lt, dim);
        if (rows >= 2)
            cv_text(r.x + lw - 1, r.y + rows - 1, 1, "0", dim);
        if (rows >= 5)
            cv_text(r.x + lw - cv_text_width(lm), r.y + rows - 1 - rows / 2,
                    lw, lm, dim);
    }
}

static void graph_info(panel_t *p, const snapshot_t *s, char *buf, size_t n)
{
    int id = p->metric, cnt;
    char v[24];

    (void)s;
    buf[0] = '\0';
    if (id < 0 || (cnt = hist_count(id)) <= 0)
        return;
    fmt_value(v, sizeof v, id, hist_value(id, cnt - 1), 0);
    snprintf(buf, n, "now %s", v);
}

static const char *graph_title(panel_t *p)
{
    return p->title[0] ? p->title : NULL;
}

static int graph_key(panel_t *p, const snapshot_t *s, int key)
{
    int m = hist_metrics(), id = p->metric;

    (void)s;
    switch (key) {
    case '[': case KEY_LEFT:  id = id <= 0 ? m - 1 : id - 1; break;
    case ']': case KEY_RIGHT: id = id < 0 || id >= m - 1 ? 0 : id + 1; break;
    default:                  return -1;
    }
    if (m <= 0)
        return UI_REQ_NONE;
    graph_attach(p, id);
    ui_message("graph: %s ([ ] or Left / Right: other metrics)",
               hist_name(id));
    return UI_REQ_NONE;
}

const panel_ops_t PANEL_GRAPH = {
    "graph", "Graph", 1, 1, 12, 3,
    graph_pref_h, NULL, graph_draw, graph_info, graph_key, NULL, NULL,
    graph_title,
};
