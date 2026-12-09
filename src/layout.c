/*
 * layout.c - parser and geometry of the split tree.
 */
#include "layout.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "glyphs.h"
#include "sysstats.h"
#include "theme.h"

enum { N_LEAF, N_VSPLIT, N_HSPLIT };
enum { S_PCT, S_FIXED, S_AUTO };

#define MAX_NODES (2 * LAYOUT_MAX_PANELS)

typedef struct {
    int kind;
    int size_kind, size;
    int a, b;               /* children (node indices)  */
    int panel;              /* leaf: panel index        */
    rect_t rect;
} node_t;

static node_t g_nodes[MAX_NODES];
static int g_nnodes, g_root = -1;
static panel_t g_panels[LAYOUT_MAX_PANELS];
static int g_npanels;
static int g_slot = -1;     /* built-in layout: the topmem/watch panel */
static int g_strip = -1;    /* built-in layout: the procs/guard split node */
static int g_strip_on;      /* ... shows its guard strip                   */
static int g_overlay = -1;  /* the detail overlay panel (no 'detail' leaf) */
static int g_host = -1;     /* ... the panel it covers while open          */
static rect_t g_sep;        /* ... separator when side by side (w = 0: none) */
static int g_metric[LAYOUT_MAX_PANELS];  /* graph metrics while parsing */

/*
 * The guard strip is part of the built-in layout from the start, so its
 * panel keeps its state; while there are no rules the split gives every
 * row to procs and the strip has no area at all (see compute()). Its
 * "70%" is never used as such: when on, the strip takes its comfortable
 * height, at most STRIP_MAX_PCT of the space.
 */
#define STRIP_MAX_PCT 40

static const char DEFAULT_LAYOUT[] =
    "vsplit(auto, header, vsplit(auto, hsplit(50%, cpu, topmem), "
    "vsplit(70%, procs, guard)))";

const char *layout_default(void)
{
    return DEFAULT_LAYOUT;
}

/*
 * Named layouts for --layout / layout =. "default" is the built-in one
 * (with its switchable slot and guard strip); the others are ordinary
 * expressions, so they behave exactly as if typed.
 */
static const struct {
    const char *name, *expr;
} PRESETS[] = {
    { "default", DEFAULT_LAYOUT },
    { "server",
      "vsplit(auto, header, vsplit(40%, hsplit(50%, vsplit(50%, cpu, "
      "graph:cpu), vsplit(50%, net, disk)), procs))" },
    { "laptop",
      "vsplit(auto, header, vsplit(40%, hsplit(50%, vsplit(auto, mem, cpu), "
      "vsplit(50%, temp, psi)), procs))" },
};

const char *layout_presets(void)
{
    return "default server laptop";
}

/* The preset expr names (surrounding blanks ignored), or NULL. */
static const char *preset_expr(const char *expr)
{
    size_t i, len;

    while (isspace((unsigned char)*expr))
        expr++;
    len = strlen(expr);
    while (len > 0 && isspace((unsigned char)expr[len - 1]))
        len--;
    for (i = 0; i < sizeof PRESETS / sizeof PRESETS[0]; i++)
        if (strlen(PRESETS[i].name) == len &&
            strncmp(PRESETS[i].name, expr, len) == 0)
            return PRESETS[i].expr;
    return NULL;
}

/*
 * Why a slot and not two built-in layouts: the panels keep their state
 * (the process list selection and scroll, the focus index) when the watch
 * list fills or empties, and nothing is parsed or allocated at run time.
 */
int layout_auto_watch(int on)
{
    panel_t *p;
    const panel_ops_t *want = on ? &PANEL_WATCH : &PANEL_TOPMEM;

    if (g_slot < 0 || g_panels[g_slot].ops == want)
        return 0;
    p = &g_panels[g_slot];
    memset(p, 0, sizeof *p);
    p->ops = want;
    p->sel_pid = -1;
    return 1;
}

int layout_auto_guard(int on)
{
    on = on != 0;
    if (g_strip < 0 || g_strip_on == on)
        return 0;
    g_strip_on = on;
    return 1;
}

int layout_shows_guard(void)
{
    int i;

    for (i = 0; i < g_npanels; i++)
        if (g_panels[i].ops == &PANEL_GUARD)
            return 1;
    return 0;
}

int layout_shows_watch(void)
{
    int i;

    if (g_slot >= 0)
        return 1;
    for (i = 0; i < g_npanels; i++)
        if (g_panels[i].ops == &PANEL_WATCH)
            return 1;
    return 0;
}

int layout_detail_panel(void)
{
    int i;

    if (g_overlay >= 0)
        return g_overlay;
    for (i = 0; i < g_npanels; i++)
        if (g_panels[i].ops == &PANEL_DETAIL)
            return i;
    return -1;
}

int layout_detail_is_overlay(void)
{
    return g_overlay >= 0;
}

void layout_detail_host(int host)
{
    if (g_overlay < 0 || host == g_overlay || host >= g_npanels)
        return;
    g_host = host;
    if (host < 0) {
        g_panels[g_overlay].rect = (rect_t){ 0, 0, 0, 0 };
        g_panels[g_overlay].folded = 1;
    }
}

int layout_detail_hosted(void)
{
    return g_overlay >= 0 ? g_host : -1;
}

int layout_npanels(void)
{
    return g_npanels;
}

panel_t *layout_panel(int i)
{
    return (i >= 0 && i < g_npanels) ? &g_panels[i] : NULL;
}

/* ------------------------------------------------------------------ */
/* parser                                                              */
/* ------------------------------------------------------------------ */

typedef struct {
    const char *src;
    size_t pos;
    char *err;
    size_t errcap;
    int failed;
} parser_t;

static void fail(parser_t *ps, size_t at, const char *fmt, const char *arg)
{
    char msg[320];
    int n;

    if (ps->failed)
        return;
    ps->failed = 1;
    snprintf(msg, sizeof msg, fmt, arg ? arg : "");
    n = snprintf(ps->err, ps->errcap,
                 "layout: %s at column %zu\n  %s\n  %*s^",
                 msg, at + 1, ps->src, (int)at, "");
    (void)n;
}

static void skip_ws(parser_t *ps)
{
    while (isspace((unsigned char)ps->src[ps->pos]))
        ps->pos++;
}

static int expect(parser_t *ps, char c)
{
    char what[4] = { '\'', c, '\'', 0 };

    skip_ws(ps);
    if (ps->src[ps->pos] != c) {
        fail(ps, ps->pos, ps->src[ps->pos] ? "expected %s" : "expected %s, "
             "found the end", what);
        return -1;
    }
    ps->pos++;
    return 0;
}

static size_t word(parser_t *ps)
{
    size_t start = ps->pos;

    while (isalnum((unsigned char)ps->src[ps->pos]) || ps->src[ps->pos] == '_')
        ps->pos++;
    return ps->pos - start;
}

static int parse_size(parser_t *ps, node_t *n)
{
    size_t at;
    long v = 0;

    skip_ws(ps);
    at = ps->pos;
    if (strncmp(ps->src + at, "auto", 4) == 0 &&
        !isalnum((unsigned char)ps->src[at + 4])) {
        ps->pos += 4;
        n->size_kind = S_AUTO;
        n->size = 0;
        return 0;
    }
    if (!isdigit((unsigned char)ps->src[at])) {
        fail(ps, at, "expected a size (40%%, 12 or auto)%s", NULL);
        return -1;
    }
    while (isdigit((unsigned char)ps->src[ps->pos])) {
        v = v * 10 + (ps->src[ps->pos] - '0');
        if (v > 10000)
            v = 10000;
        ps->pos++;
    }
    if (ps->src[ps->pos] == '%') {
        ps->pos++;
        if (v < 1 || v > 99) {
            fail(ps, at, "a percentage must be between 1%% and 99%%%s", NULL);
            return -1;
        }
        n->size_kind = S_PCT;
    } else {
        if (v < 1 || v > 1000) {
            fail(ps, at, "a fixed size must be between 1 and 1000%s", NULL);
            return -1;
        }
        n->size_kind = S_FIXED;
    }
    n->size = (int)v;
    return 0;
}

/*
 * Optional ":metric" after a panel name. Only graph takes one (a graph
 * without it shows cpu). Leaves the metric id in *id, -1 for none.
 */
static int parse_arg(parser_t *ps, const panel_ops_t *ops, int *id)
{
    size_t at, len;
    char name[40];

    *id = -1;
    if (ps->src[ps->pos] != ':') {
        if (ops == &PANEL_GRAPH)
            *id = hist_find("cpu");
        return 0;
    }
    if (ops != &PANEL_GRAPH) {
        fail(ps, ps->pos, "only graph takes an argument (graph:cpu)%s",
             NULL);
        return -1;
    }
    at = ++ps->pos;
    while (isalnum((unsigned char)ps->src[ps->pos]) ||
           ps->src[ps->pos] == '.' || ps->src[ps->pos] == '_')
        ps->pos++;
    len = ps->pos - at;
    snprintf(name, sizeof name, "%.*s", (int)(len < 32 ? len : 32),
             ps->src + at);
    *id = len > 0 && len < 32 ? hist_find(name) : -1;
    if (*id < 0) {
        char known[256], msg[400];
        size_t k = 0;
        int i;

        known[0] = '\0';
        for (i = 0; i < hist_metrics() && k < sizeof known; i++)
            k += (size_t)snprintf(known + k, sizeof known - k, "%s%s",
                                  i ? " " : "", hist_name(i));
        if (len == 0)
            snprintf(msg, sizeof msg, "expected a metric after ':' "
                     "(known: %s)", known);
        else
            snprintf(msg, sizeof msg, "unknown metric '%s' (known: %s)",
                     name, known);
        fail(ps, at, "%s", msg);
        return -1;
    }
    return 0;
}

static int parse_node(parser_t *ps, int depth)
{
    size_t at, len;
    int idx;
    node_t *n;

    skip_ws(ps);
    at = ps->pos;
    if (depth > 16) {
        fail(ps, at, "layout nested too deeply%s", NULL);
        return -1;
    }
    len = word(ps);
    if (len == 0) {
        if (ps->src[at])
            fail(ps, at, "expected a panel name or vsplit/hsplit%s", NULL);
        else
            fail(ps, at, "expected a panel name or vsplit/hsplit, found "
                 "the end%s", NULL);
        return -1;
    }
    if (g_nnodes == MAX_NODES) {
        fail(ps, at, "too many nodes%s", NULL);
        return -1;
    }
    idx = g_nnodes++;
    n = &g_nodes[idx];
    memset(n, 0, sizeof *n);

    if ((len == 6 && strncmp(ps->src + at, "vsplit", 6) == 0) ||
        (len == 6 && strncmp(ps->src + at, "hsplit", 6) == 0)) {
        int a, b;

        n->kind = ps->src[at] == 'v' ? N_VSPLIT : N_HSPLIT;
        if (expect(ps, '(') < 0 || parse_size(ps, n) < 0 ||
            expect(ps, ',') < 0)
            return -1;
        if ((a = parse_node(ps, depth + 1)) < 0 || expect(ps, ',') < 0)
            return -1;
        if ((b = parse_node(ps, depth + 1)) < 0 || expect(ps, ')') < 0)
            return -1;
        g_nodes[idx].a = a;
        g_nodes[idx].b = b;
        return idx;
    }

    {
        const panel_ops_t *ops = panel_find(ps->src + at, len);
        char name[40];
        int metric;

        if (!ops) {
            char msg[256];

            snprintf(name, sizeof name, "%.*s", (int)(len < 32 ? len : 32),
                     ps->src + at);
            /* a lone word could also have been meant as a preset */
            snprintf(msg, sizeof msg, "unknown panel '%s' (known: %s%s%s)",
                     name, panel_names(), depth == 0 ? "; presets: " : "",
                     depth == 0 ? layout_presets() : "");
            fail(ps, at, "%s", msg);
            return -1;
        }
        if (g_npanels == LAYOUT_MAX_PANELS) {
            fail(ps, at, "too many panels%s", NULL);
            return -1;
        }
        if (parse_arg(ps, ops, &metric) < 0)
            return -1;
        skip_ws(ps);
        if (ps->src[ps->pos] == '(') {
            fail(ps, ps->pos, ops == &PANEL_GRAPH
                 ? "a graph takes its metric after ':' (graph:cpu)%s"
                 : "a panel takes no arguments%s", NULL);
            return -1;
        }
        n->kind = N_LEAF;
        n->panel = g_npanels;
        memset(&g_panels[g_npanels], 0, sizeof g_panels[0]);
        g_panels[g_npanels].ops = ops;
        g_panels[g_npanels].sel_pid = -1;
        /* enabled once the whole layout parsed (see layout_parse) */
        g_panels[g_npanels].metric = -1;
        g_metric[g_npanels] = metric;
        g_npanels++;
        return idx;
    }
}

int layout_parse(const char *expr, char *err, size_t errcap)
{
    parser_t ps;
    int root, i, builtin;

    /* the panels of the previous layout go away: release their history */
    for (i = 0; i < g_npanels; i++)
        if (g_panels[i].ops == &PANEL_GRAPH)
            graph_attach(&g_panels[i], -1);
    if (expr && preset_expr(expr))
        expr = preset_expr(expr);
    builtin = !expr || !*expr || expr == DEFAULT_LAYOUT;
    g_slot = -1;
    g_strip = -1;
    g_strip_on = 0;
    g_overlay = -1;
    g_host = -1;
    if (builtin)
        expr = DEFAULT_LAYOUT;
    ps.src = expr;
    ps.pos = 0;
    ps.err = err;
    ps.errcap = errcap;
    ps.failed = 0;
    g_nnodes = 0;
    g_npanels = 0;
    g_root = -1;

    root = parse_node(&ps, 0);
    if (root >= 0) {
        skip_ws(&ps);
        if (expr[ps.pos]) {
            fail(&ps, ps.pos, "unexpected text after the layout%s", NULL);
            root = -1;
        }
    }
    if (root < 0) {
        g_nnodes = g_npanels = 0;
        return -1;
    }
    g_root = root;
    for (i = 0; i < g_npanels; i++)
        if (g_panels[i].ops == &PANEL_GRAPH)
            graph_attach(&g_panels[i], g_metric[i]);
    /* no detail panel of its own: add the overlay (not in the tree) */
    if (layout_detail_panel() < 0 && g_npanels < LAYOUT_MAX_PANELS) {
        memset(&g_panels[g_npanels], 0, sizeof g_panels[0]);
        g_panels[g_npanels].ops = &PANEL_DETAIL;
        g_panels[g_npanels].sel_pid = -1;
        g_panels[g_npanels].folded = 1;
        g_overlay = g_npanels++;
    }
    if (builtin) {
        for (i = 0; i < g_npanels; i++)
            if (g_panels[i].ops == &PANEL_TOPMEM)
                g_slot = i;
        for (i = 0; i < g_nnodes; i++)
            if (g_nodes[i].kind == N_VSPLIT &&
                g_nodes[g_nodes[i].b].kind == N_LEAF &&
                g_panels[g_nodes[g_nodes[i].b].panel].ops == &PANEL_GUARD)
                g_strip = i;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* geometry                                                            */
/* ------------------------------------------------------------------ */

static int node_min(int i, int vertical)
{
    const node_t *n = &g_nodes[i];

    if (n->kind == N_LEAF) {
        const panel_ops_t *o = g_panels[n->panel].ops;
        return vertical ? o->min_h : o->min_w;
    }
    if ((n->kind == N_VSPLIT) == vertical)
        return node_min(n->a, vertical) + node_min(n->b, vertical) +
               (n->kind == N_HSPLIT ? 1 : 0);
    {
        int a = node_min(n->a, vertical), b = node_min(n->b, vertical);
        return a > b ? a : b;
    }
}

static int split_first(const node_t *n, int space, int auto_size)
{
    switch (n->size_kind) {
    case S_PCT:   return (space * n->size + 50) / 100;
    case S_FIXED: return n->size;
    default:      return auto_size;
    }
}

/* Comfortable height of a node for a width. */
static int node_pref_h(int i, const snapshot_t *s, int w)
{
    const node_t *n = &g_nodes[i];

    if (n->kind == N_LEAF) {
        panel_t *p = &g_panels[n->panel];
        return p->ops->pref_h ? p->ops->pref_h(p, s, w) : p->ops->min_h;
    }
    if (n->kind == N_VSPLIT)
        return node_pref_h(n->a, s, w) + node_pref_h(n->b, s, w);
    {
        int wa = split_first(n, w - 1, (w - 1) / 2);
        int a = node_pref_h(n->a, s, wa), b = node_pref_h(n->b, s, w - 1 - wa);
        return a > b ? a : b;
    }
}

/*
 * The open overlay takes the host's rectangle r: the right half of it
 * (with a separator) when wide, else all of it. Side by side keeps the
 * list usable next to the detail on big screens; on a small one both
 * would be too cramped to read, so the detail covers the list.
 */
static void place_overlay(rect_t r)
{
    panel_t *o = &g_panels[g_overlay], *h = &g_panels[g_host];

    if (r.w >= LAYOUT_SIDE_W) {
        /* the same column as an hsplit(50%) above, so the separators
         * meet in one junction */
        int lw = ((r.w - 1) * 50 + 50) / 100;

        h->rect = (rect_t){ r.x, r.y, lw, r.h };
        o->rect = (rect_t){ r.x + lw + 1, r.y, r.w - lw - 1, r.h };
        g_sep = (rect_t){ r.x + lw, r.y, 1, r.h };
    } else {
        h->rect = (rect_t){ r.x, r.y, 0, r.h };
        o->rect = r;
    }
}

static void compute(int i, rect_t r, const snapshot_t *s)
{
    node_t *n = &g_nodes[i];
    int vertical, space, first, mina, minb;

    n->rect = r;
    if (n->kind == N_LEAF) {
        g_panels[n->panel].rect = r;
        if (n->panel == g_host && g_overlay >= 0)
            place_overlay(r);
        return;
    }
    vertical = n->kind == N_VSPLIT;
    space = vertical ? r.h : r.w - 1;
    if (space < 0)
        space = 0;

    if (i == g_strip) {
        /* off: procs gets everything; on: the strip's comfortable height,
         * capped, never squeezing procs below its minimum */
        int hb = 0;

        if (g_strip_on) {
            int cap = space * STRIP_MAX_PCT / 100;

            hb = node_pref_h(n->b, s, r.w);
            if (hb > cap)
                hb = cap;
            if (hb < node_min(n->b, 1))
                hb = node_min(n->b, 1);
            if (space - hb < node_min(n->a, 1))
                hb = space - node_min(n->a, 1);
            if (hb < 0)
                hb = 0;
        }
        compute(n->a, (rect_t){ r.x, r.y, r.w, space - hb }, s);
        compute(n->b, (rect_t){ r.x, r.y + space - hb, r.w, hb }, s);
        return;
    }
    if (n->size_kind == S_AUTO) {
        int pref = vertical ? node_pref_h(n->a, s, r.w) : space / 2;
        if (vertical && pref > space / 2)
            pref = space / 2;
        first = pref;
    } else {
        first = split_first(n, space, 0);
    }
    mina = node_min(n->a, vertical);
    minb = node_min(n->b, vertical);
    if (first > space - minb)
        first = space - minb;
    if (first < mina)
        first = mina;
    if (first > space)
        first = space;
    if (first < 0)
        first = 0;

    if (vertical) {
        compute(n->a, (rect_t){ r.x, r.y, r.w, first }, s);
        compute(n->b, (rect_t){ r.x, r.y + first, r.w, r.h - first }, s);
    } else {
        compute(n->a, (rect_t){ r.x, r.y, first, r.h }, s);
        compute(n->b, (rect_t){ r.x + first + 1, r.y, space - first, r.h }, s);
    }
}

void layout_compute(rect_t area, const snapshot_t *s)
{
    g_sep = (rect_t){ 0, 0, 0, 0 };
    if (g_overlay >= 0)
        g_panels[g_overlay].rect = (rect_t){ 0, 0, 0, 0 };
    if (g_root >= 0)
        compute(g_root, area, s);
}

/* ------------------------------------------------------------------ */
/* drawing                                                             */
/* ------------------------------------------------------------------ */

static void draw_title(panel_t *p, const snapshot_t *s, int focused)
{
    rect_t r = p->rect;
    style_t rule = theme_style(focused ? ROLE_BORDER_FOCUS : ROLE_BORDER);
    style_t ts = theme_style(focused ? ROLE_TITLE_FOCUS : ROLE_TITLE);
    char t[64], info[160];
    int tw, iw = 0;

    cv_hline(r.x, r.y, r.w, rule);
    if (r.w < 4)
        return;
    {
        const char *title = p->ops->dyn_title ? p->ops->dyn_title(p) : NULL;

        snprintf(t, sizeof t, " %s ", title ? title : p->ops->title);
    }
    tw = cv_text(r.x + 1, r.y, r.w - 2, t, ts);

    info[0] = '\0';
    if (p->ops->info && !p->folded)
        p->ops->info(p, s, info, sizeof info);
    if (info[0]) {
        char pad[sizeof info + 8];      /* " …" + info + " " */
        const char *t = info;
        int avail = r.w - (1 + tw + 1) - 1 - 2;

        /* too long: keep the end (counts live there), mark the cut */
        while (*t && cv_text_width(t) > avail - 1) {
            t++;
            while ((*t & 0xC0) == 0x80)
                t++;
        }
        if (t == info)
            snprintf(pad, sizeof pad, " %s ", info);
        else
            snprintf(pad, sizeof pad, " %s%s ", glyphs_ascii() ? "<" : "\xe2\x80\xa6", t);
        iw = cv_text_width(pad);
        if (*t && avail >= 6 && 1 + tw + 1 + iw + 1 <= r.w)
            cv_text(r.x + r.w - 1 - iw, r.y, iw, pad, theme_style(ROLE_DIM));
    }
}

static void draw_leaf(int idx, const snapshot_t *s, int focus)
{
    panel_t *p = &g_panels[idx];
    const panel_ops_t *o = p->ops;
    rect_t r = p->rect, c = r;
    int focused = idx == focus;

    if (r.w <= 0 || r.h <= 0) {
        p->folded = 1;
        return;
    }
    p->folded = r.w < o->min_w || r.h < o->min_h;
    if (o->titled) {
        c.y++;
        c.h--;
    }
    if (!p->folded && c.h > 0)
        o->draw(p, s, c, focused);
    if (o->titled)
        draw_title(p, s, focused);
}

static void draw_node(int i, const snapshot_t *s, int focus)
{
    const node_t *n = &g_nodes[i];

    if (n->kind != N_LEAF) {
        if (n->kind == N_HSPLIT) {
            const node_t *a = &g_nodes[n->a];
            int x = a->rect.x + a->rect.w;

            if (n->rect.h > 0 && x < n->rect.x + n->rect.w)
                cv_vline(x, n->rect.y, n->rect.h, theme_style(ROLE_BORDER));
        }
        draw_node(n->a, s, focus);
        draw_node(n->b, s, focus);
        return;
    }

    draw_leaf(n->panel, s, focus);
}

void layout_draw(const snapshot_t *s, int focus)
{
    if (g_root >= 0)
        draw_node(g_root, s, focus);
    if (g_overlay >= 0) {
        if (g_host < 0) {
            g_panels[g_overlay].folded = 1;
            return;
        }
        if (g_sep.w > 0 && g_sep.h > 0)
            cv_vline(g_sep.x, g_sep.y, g_sep.h, theme_style(ROLE_BORDER));
        draw_leaf(g_overlay, s, focus);
    }
}

int layout_panel_at(int x, int y)
{
    int i;

    for (i = 0; i < layout_npanels(); i++) {
        rect_t r = layout_panel(i)->rect;

        if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h)
            return i;
    }
    return -1;
}
