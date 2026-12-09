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
/* per-panel flags from the panel argument */
#define P_SLOT  1           /* topmem:watch - topmem, watch while watching */
#define P_STRIP 2           /* guard:auto - a strip only while needed     */
static int g_pflags[LAYOUT_MAX_PANELS];
static int g_strip_on;      /* guard:auto strips are open                  */
static int g_remap[LAYOUT_MAX_PANELS];   /* old panel -> new (last rebuild) */
static int g_remap_n;
static int g_overlay = -1;  /* the detail overlay panel (no 'detail' leaf) */
static int g_host = -1;     /* ... the panel it covers while open          */
static rect_t g_sep;        /* ... separator when side by side (w = 0: none) */
static int g_metric[LAYOUT_MAX_PANELS];  /* graph metrics while parsing */

/*
 * A guard:auto panel that is the second child of a vsplit is a strip: it
 * is part of the layout from the start, so its panel keeps its state;
 * while there are no rules the split gives every row to the first child
 * and the strip has no area at all (see compute()). The split's size is
 * never used as such: when on, the strip takes its comfortable height, at
 * most STRIP_MAX_PCT of the space.
 */
#define STRIP_MAX_PCT 40

static const char DEFAULT_LAYOUT[] =
    "vsplit(auto, header, vsplit(auto, hsplit(50%, cpu, topmem:watch), "
    "vsplit(70%, procs, guard:auto)))";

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
    const panel_ops_t *want = on ? &PANEL_WATCH : &PANEL_TOPMEM;
    int i, changed = 0;

    for (i = 0; i < g_npanels; i++) {
        panel_t *p = &g_panels[i];

        if (!(g_pflags[i] & P_SLOT) || p->ops == want)
            continue;
        memset(p, 0, sizeof *p);
        p->ops = want;
        p->sel_pid = -1;
        p->metric = -1;
        changed = 1;
    }
    return changed;
}

static int is_strip(int i)
{
    const node_t *n = &g_nodes[i];

    return n->kind == N_VSPLIT && g_nodes[n->b].kind == N_LEAF &&
           (g_pflags[g_nodes[n->b].panel] & P_STRIP);
}

int layout_auto_guard(int on)
{
    int i, any = 0;

    on = on != 0;
    for (i = 0; i < g_nnodes; i++)
        if (is_strip(i))
            any = 1;
    if (!any || g_strip_on == on) {
        g_strip_on = on;
        return 0;
    }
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

    for (i = 0; i < g_npanels; i++)
        if (g_panels[i].ops == &PANEL_WATCH || (g_pflags[i] & P_SLOT))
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
static int parse_arg(parser_t *ps, const panel_ops_t *ops, int *id,
                     int *flags)
{
    size_t at, len;
    char name[40];

    *id = -1;
    *flags = 0;
    if (ps->src[ps->pos] != ':') {
        if (ops == &PANEL_GRAPH)
            *id = hist_find("cpu");
        return 0;
    }
    if (ops != &PANEL_GRAPH && ops != &PANEL_TOPMEM && ops != &PANEL_GUARD) {
        fail(ps, ps->pos, "only graph, topmem and guard take an argument "
             "(graph:cpu, topmem:watch, guard:auto)%s", NULL);
        return -1;
    }
    at = ++ps->pos;
    while (isalnum((unsigned char)ps->src[ps->pos]) ||
           ps->src[ps->pos] == '.' || ps->src[ps->pos] == '_')
        ps->pos++;
    len = ps->pos - at;
    if (ops != &PANEL_GRAPH) {
        const char *want = ops == &PANEL_TOPMEM ? "watch" : "auto";

        if (len != strlen(want) || strncmp(ps->src + at, want, len) != 0) {
            fail(ps, at, ops == &PANEL_TOPMEM
                 ? "topmem only takes ':watch' (shown as watch while "
                   "processes are watched)%s"
                 : "guard only takes ':auto' (a strip shown only while "
                   "there are rules)%s", NULL);
            return -1;
        }
        *flags = ops == &PANEL_TOPMEM ? P_SLOT : P_STRIP;
        return 0;
    }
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
        int metric, flags;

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
        if (parse_arg(ps, ops, &metric, &flags) < 0)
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
        g_pflags[g_npanels] = flags;
        g_npanels++;
        return idx;
    }
}

static int parse(const char *expr, char *err, size_t errcap)
{
    parser_t ps;
    int root, i;

    /* the panels of the previous layout go away: release their history */
    for (i = 0; i < g_npanels; i++)
        if (g_panels[i].ops == &PANEL_GRAPH)
            graph_attach(&g_panels[i], -1);
    if (!expr || !*expr)
        expr = DEFAULT_LAYOUT;
    if (preset_expr(expr))
        expr = preset_expr(expr);
    g_overlay = -1;
    g_host = -1;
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
        g_pflags[g_npanels] = 0;
        g_overlay = g_npanels++;
    }
    return 0;
}

int layout_parse(const char *expr, char *err, size_t errcap)
{
    int i;

    g_remap_n = 0;
    for (i = 0; i < LAYOUT_MAX_PANELS; i++)
        g_remap[i] = -1;
    return parse(expr, err, errcap);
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

    if (is_strip(i)) {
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

/* ------------------------------------------------------------------ */
/* serialization                                                       */
/* ------------------------------------------------------------------ */

/*
 * One edit applied while writing the tree out (see rebuild()): the tree
 * itself is never changed in place, the edited text is parsed again.
 */
enum { E_NONE, E_SPLIT, E_REPLACE, E_REMOVE, E_SWAP };

typedef struct {
    int op, node, vertical;
    const char *leaf;           /* E_SPLIT, E_REPLACE: the new panel     */
    /* results */
    int nodes;                  /* nodes written so far (preorder index) */
    int focus;                  /* index of the node to select after it  */
    int map[LAYOUT_MAX_PANELS]; /* new panel index -> old (-1 = new)     */
    int nmap;
} edit_t;

typedef struct {
    char *buf;
    size_t cap, len;
    int over;
} out_t;

static void put(out_t *o, const char *s)
{
    size_t n = strlen(s);

    if (o->len + n >= o->cap) {
        o->over = 1;
        n = o->cap > o->len + 1 ? o->cap - o->len - 1 : 0;
    }
    memcpy(o->buf + o->len, s, n);
    o->len += n;
    o->buf[o->len] = '\0';
}

static void put_leaf_name(out_t *o, int panel)
{
    const panel_t *p = &g_panels[panel];

    if (g_pflags[panel] & P_SLOT) {
        put(o, "topmem:watch");
    } else if (g_pflags[panel] & P_STRIP) {
        put(o, "guard:auto");
    } else if (p->ops == &PANEL_GRAPH) {
        put(o, "graph:");
        put(o, p->metric >= 0 ? hist_name(p->metric) : "cpu");
    } else {
        put(o, p->ops->name);
    }
}

static void put_size(out_t *o, const node_t *n)
{
    char t[16];

    if (n->size_kind == S_AUTO)
        snprintf(t, sizeof t, "auto");
    else
        snprintf(t, sizeof t, "%d%s", n->size, n->size_kind == S_PCT ? "%" : "");
    put(o, t);
}

static int parent_of(int i)
{
    int k;

    for (k = 0; k < g_nnodes; k++)
        if (g_nodes[k].kind != N_LEAF && (g_nodes[k].a == i || g_nodes[k].b == i))
            return k;
    return -1;
}

static void ser(out_t *o, int i, edit_t *e);

static void ser_leaf(out_t *o, int panel, edit_t *e)
{
    if (e && e->nmap < LAYOUT_MAX_PANELS)
        e->map[e->nmap++] = panel;
    put_leaf_name(o, panel);
}

static void ser_new(out_t *o, edit_t *e)
{
    if (e->nmap < LAYOUT_MAX_PANELS)
        e->map[e->nmap++] = -1;
    put(o, e->leaf);
}

static void ser(out_t *o, int i, edit_t *e)
{
    const node_t *n = &g_nodes[i];

    if (e && e->op == E_REMOVE && n->kind != N_LEAF &&
        (n->a == e->node || n->b == e->node)) {
        /* the sibling takes the split's place */
        e->focus = e->nodes;
        ser(o, n->a == e->node ? n->b : n->a, e);
        return;
    }
    if (e && i == e->node) {
        switch (e->op) {
        case E_SPLIT:
            put(o, e->vertical ? "vsplit(50%, " : "hsplit(50%, ");
            e->nodes += 2;      /* the split and the old panel */
            ser_leaf(o, n->panel, e);
            put(o, ", ");
            e->focus = e->nodes++;
            ser_new(o, e);
            put(o, ")");
            return;
        case E_REPLACE:
            e->focus = e->nodes++;
            ser_new(o, e);
            return;
        case E_SWAP:
            e->focus = e->nodes++;
            put(o, n->kind == N_VSPLIT ? "vsplit(" : "hsplit(");
            put_size(o, n);
            put(o, ", ");
            ser(o, n->b, e);
            put(o, ", ");
            ser(o, n->a, e);
            put(o, ")");
            return;
        default:
            break;
        }
    }
    if (e)
        e->nodes++;
    if (n->kind == N_LEAF) {
        ser_leaf(o, n->panel, e);
        return;
    }
    put(o, n->kind == N_VSPLIT ? "vsplit(" : "hsplit(");
    put_size(o, n);
    put(o, ", ");
    ser(o, n->a, e);
    put(o, ", ");
    ser(o, n->b, e);
    put(o, ")");
}

int layout_to_string(char *buf, size_t n)
{
    out_t o = { buf, n, 0, 0 };

    if (n == 0)
        return -1;
    buf[0] = '\0';
    if (g_root >= 0)
        ser(&o, g_root, NULL);
    return o.over ? -1 : 0;
}

const char *layout_preset_name(void)
{
    char t[512];
    size_t i;

    if (layout_to_string(t, sizeof t) < 0)
        return NULL;
    for (i = 0; i < sizeof PRESETS / sizeof PRESETS[0]; i++)
        if (strcmp(t, PRESETS[i].expr) == 0)
            return PRESETS[i].name;
    return NULL;
}

/* ------------------------------------------------------------------ */
/* outline and edits (the setup screen)                                */
/* ------------------------------------------------------------------ */

static int items_walk(int i, int depth, layout_item_t *out, int max, int k)
{
    const node_t *n = &g_nodes[i];

    if (k < max) {
        layout_item_t *it = &out[k];
        out_t o = { it->text, sizeof it->text, 0, 0 };

        it->node = i;
        it->depth = depth;
        it->panel = n->kind == N_LEAF ? n->panel : -1;
        it->split = n->kind == N_VSPLIT ? 'v' : n->kind == N_HSPLIT ? 'h' : 0;
        it->text[0] = '\0';
        if (n->kind == N_LEAF) {
            put_leaf_name(&o, n->panel);
        } else {
            put(&o, n->kind == N_VSPLIT ? "vsplit " : "hsplit ");
            if (is_strip(i))
                put(&o, "strip");
            else
                put_size(&o, n);
        }
    }
    k++;
    if (n->kind != N_LEAF) {
        k = items_walk(n->a, depth + 1, out, max, k);
        k = items_walk(n->b, depth + 1, out, max, k);
    }
    return k;
}

int layout_items(layout_item_t *out, int max)
{
    return g_root >= 0 ? items_walk(g_root, 0, out, max, 0) : 0;
}

int layout_node_of_panel(int panel)
{
    int i;

    if (panel == g_overlay && g_host >= 0)
        panel = g_host;
    for (i = 0; i < g_nnodes; i++)
        if (g_nodes[i].kind == N_LEAF && g_nodes[i].panel == panel)
            return i;
    return -1;
}

int layout_node_panel(int node)
{
    if (node < 0 || node >= g_nnodes || g_nodes[node].kind != N_LEAF)
        return -1;
    return g_nodes[node].panel;
}

rect_t layout_node_rect(int node)
{
    if (node < 0 || node >= g_nnodes)
        return (rect_t){ 0, 0, 0, 0 };
    return g_nodes[node].rect;
}

int layout_remap(int old)
{
    if (old < 0 || old >= g_remap_n)
        return -1;
    return g_remap[old];
}

/* Parse text as the new layout and carry over the state of the panels
 * that survive (map: new panel -> old, -1 = new; NULL = match panels of
 * the same kind in order). On failure the old layout (old_text) is put
 * back as it was. */
static panel_t g_saved[LAYOUT_MAX_PANELS];

static int reload(const char *text, const char *old_text, const int *map,
                  int nmap, char *err, size_t errcap)
{
    int old_n = g_npanels, old_overlay = g_overlay, old_host = g_host;
    int i, k, ok;

    memcpy(g_saved, g_panels, sizeof g_saved);
    ok = parse(text, err, errcap) == 0;
    for (i = 0; i < LAYOUT_MAX_PANELS; i++)
        g_remap[i] = -1;
    g_remap_n = old_n;
    if (!ok) {
        char e2[256];

        /* the old text parsed before: it parses again, same panels */
        parse(old_text, e2, sizeof e2);
        for (i = 0; i < old_n && i < g_npanels; i++)
            g_remap[i] = i;
    } else if (map) {
        for (i = 0; i < nmap && i < g_npanels; i++)
            if (map[i] >= 0 && map[i] < old_n)
                g_remap[map[i]] = i;
    } else {
        for (i = 0; i < g_npanels; i++) {
            if (i == g_overlay)
                continue;
            for (k = 0; k < old_n; k++)
                if (k != old_overlay && g_remap[k] < 0 &&
                    g_saved[k].ops == g_panels[i].ops) {
                    g_remap[k] = i;
                    break;
                }
        }
    }
    if (ok && old_overlay >= 0 && g_overlay >= 0)
        g_remap[old_overlay] = g_overlay;
    for (i = 0; i < old_n; i++) {
        panel_t *p;
        int metric;
        char title[sizeof g_saved[0].title];

        k = g_remap[i];
        if (k < 0)
            continue;
        p = &g_panels[k];
        if (p->ops != g_saved[i].ops && !(g_pflags[k] & P_SLOT)) {
            g_remap[i] = -1;
            continue;
        }
        /* the graph metric belongs to the new panel (graph_attach) */
        metric = p->metric;
        memcpy(title, p->title, sizeof title);
        *p = g_saved[i];
        p->metric = metric;
        memcpy(p->title, title, sizeof title);
    }
    if (g_overlay >= 0 && old_host >= 0)
        g_host = g_remap[old_host];
    if (g_overlay >= 0 && g_host < 0) {
        g_panels[g_overlay].rect = (rect_t){ 0, 0, 0, 0 };
        g_panels[g_overlay].folded = 1;
    }
    return ok ? 0 : -1;
}

static int apply_edit(edit_t *e, char *err, size_t errcap)
{
    char old_text[1024], text[1024];
    out_t o = { text, sizeof text, 0, 0 };

    if (layout_to_string(old_text, sizeof old_text) < 0) {
        snprintf(err, errcap, "layout too long");
        return -1;
    }
    e->nodes = 0;
    e->focus = -1;
    e->nmap = 0;
    ser(&o, g_root, e);
    if (o.over) {
        snprintf(err, errcap, "layout too long");
        return -1;
    }
    if (reload(text, old_text, e->map, e->nmap, err, errcap) < 0)
        return -1;
    return e->focus;
}

int layout_edit_split(int node, int vertical, const char *leaf,
                      char *err, size_t errcap)
{
    edit_t e;

    memset(&e, 0, sizeof e);
    if (node < 0 || node >= g_nnodes || g_nodes[node].kind != N_LEAF) {
        snprintf(err, errcap, "select a panel to split");
        return -1;
    }
    e.op = E_SPLIT;
    e.node = node;
    e.vertical = vertical;
    e.leaf = leaf;
    return apply_edit(&e, err, errcap);
}

int layout_edit_replace(int node, const char *leaf, char *err, size_t errcap)
{
    edit_t e;

    memset(&e, 0, sizeof e);
    if (node < 0 || node >= g_nnodes || g_nodes[node].kind != N_LEAF) {
        snprintf(err, errcap, "select a panel to change");
        return -1;
    }
    e.op = E_REPLACE;
    e.node = node;
    e.leaf = leaf;
    return apply_edit(&e, err, errcap);
}

int layout_edit_remove(int node, char *err, size_t errcap)
{
    edit_t e;

    memset(&e, 0, sizeof e);
    if (node < 0 || node >= g_nnodes) {
        snprintf(err, errcap, "nothing selected");
        return -1;
    }
    if (node == g_root) {
        snprintf(err, errcap, "the whole layout cannot be removed");
        return -1;
    }
    e.op = E_REMOVE;
    e.node = node;
    return apply_edit(&e, err, errcap);
}

int layout_edit_swap(int node, char *err, size_t errcap)
{
    edit_t e;

    memset(&e, 0, sizeof e);
    if (node < 0 || node >= g_nnodes || g_nodes[node].kind == N_LEAF) {
        snprintf(err, errcap, "select a split to swap its two sides");
        return -1;
    }
    e.op = E_SWAP;
    e.node = node;
    return apply_edit(&e, err, errcap);
}

/* Another layout (a preset or any expression): panels of the same kind
 * keep their state, in order. */
int layout_load(const char *expr, char *err, size_t errcap)
{
    char old_text[1024];

    if (layout_to_string(old_text, sizeof old_text) < 0) {
        snprintf(err, errcap, "layout too long");
        return -1;
    }
    return reload(expr, old_text, NULL, 0, err, errcap);
}

/* ------------------------------------------------------------------ */
/* sizes: + / -, Alt+arrows and dragging a border                      */
/* ------------------------------------------------------------------ */

static int split_space(const node_t *n)
{
    int sp = n->kind == N_VSPLIT ? n->rect.h : n->rect.w - 1;

    return sp > 0 ? sp : 0;
}

static int split_cur(const node_t *n)
{
    const node_t *a = &g_nodes[n->a];

    return n->kind == N_VSPLIT ? a->rect.h : a->rect.w;
}

/* Put the first child at first cells, within the minimums. Fixed sizes
 * stay fixed; percentages and auto become a percentage, so the split keeps
 * scaling with the window. Returns 1 if the size changed. */
static int set_first(int i, int first)
{
    node_t *n = &g_nodes[i];
    int vertical = n->kind == N_VSPLIT, space = split_space(n);
    int mina = node_min(n->a, vertical), minb = node_min(n->b, vertical);
    int cur = split_cur(n), oldk = n->size_kind, olds = n->size;

    if (first > space - minb)
        first = space - minb;
    if (first < mina)
        first = mina;
    if (first < 1)
        first = 1;
    if (n->size_kind == S_FIXED) {
        n->size = first > 1000 ? 1000 : first;
    } else {
        int pct = space > 0 ? (first * 100 + space / 2) / space : 50;

        if (n->size_kind == S_PCT && pct == n->size && first != cur)
            pct += first > cur ? 1 : -1;
        if (pct < 1)
            pct = 1;
        if (pct > 99)
            pct = 99;
        n->size_kind = S_PCT;
        n->size = pct;
    }
    return n->size_kind != oldk || n->size != olds;
}

int layout_split_step(int node, int delta)
{
    node_t *n;

    if (node < 0 || node >= g_nnodes || g_nodes[node].kind == N_LEAF ||
        is_strip(node))
        return 0;
    n = &g_nodes[node];
    if (n->size_kind == S_FIXED) {
        n->size += delta;
        if (n->size < 1)
            n->size = 1;
        if (n->size > 1000)
            n->size = 1000;
        return 1;
    }
    if (n->size_kind == S_AUTO) {
        /* start from what auto gives now */
        int space = split_space(n);

        n->size_kind = S_PCT;
        n->size = space > 0 ? (split_cur(n) * 100 + space / 2) / space : 50;
    }
    n->size += delta * 5;
    if (n->size < 1)
        n->size = 1;
    if (n->size > 99)
        n->size = 99;
    return 1;
}

int layout_split_set(int node, const char *text, char *err, size_t errcap)
{
    node_t tmp;
    parser_t ps;

    if (node < 0 || node >= g_nnodes || g_nodes[node].kind == N_LEAF) {
        snprintf(err, errcap, "select a split to size");
        return -1;
    }
    ps.src = text;
    ps.pos = 0;
    ps.err = err;
    ps.errcap = errcap;
    ps.failed = 0;
    if (parse_size(&ps, &tmp) < 0)
        return -1;
    skip_ws(&ps);
    if (text[ps.pos]) {
        snprintf(err, errcap, "a size is 40%%, 12 or auto");
        return -1;
    }
    g_nodes[node].size_kind = tmp.size_kind;
    g_nodes[node].size = tmp.size;
    return 0;
}

int layout_split_size(int node, char *buf, size_t n)
{
    out_t o = { buf, n, 0, 0 };

    if (n)
        buf[0] = '\0';
    if (node < 0 || node >= g_nnodes || g_nodes[node].kind == N_LEAF)
        return -1;
    put_size(&o, &g_nodes[node]);
    return 0;
}

int layout_grow(int panel, int dx, int dy, char *msg, size_t n)
{
    int leaf = layout_node_of_panel(panel), i = leaf, horiz = dx != 0;
    int d = horiz ? dx : dy;

    if (leaf < 0) {
        snprintf(msg, n, "this panel is not in the layout");
        return -1;
    }
    while (i >= 0) {
        int p = parent_of(i);
        const node_t *pn;

        if (p < 0)
            break;
        pn = &g_nodes[p];
        if ((pn->kind == N_HSPLIT) == horiz && !is_strip(p)) {
            int in_a = pn->a == i;
            int cur = split_cur(pn);

            if (!set_first(p, cur + (in_a ? d : -d))) {
                snprintf(msg, n, "the panel cannot get %s",
                         d > 0 ? "bigger" : "smaller");
                return 0;
            }
            {
                char sz[16];

                layout_split_size(p, sz, sizeof sz);
                snprintf(msg, n, "%s %s", pn->kind == N_VSPLIT ? "vsplit"
                         : "hsplit", sz);
            }
            return 1;
        }
        i = p;
    }
    snprintf(msg, n, horiz ? "no split beside this panel"
                           : "no split above or below this panel");
    return -1;
}

int layout_border_at(int x, int y)
{
    int i, best = -1;

    for (i = 0; i < g_nnodes; i++) {
        const node_t *n = &g_nodes[i];

        if (n->kind == N_LEAF || is_strip(i) || n->rect.w <= 0 ||
            n->rect.h <= 0)
            continue;
        if (n->kind == N_HSPLIT) {
            const node_t *a = &g_nodes[n->a];

            if (x == a->rect.x + a->rect.w && y >= n->rect.y &&
                y < n->rect.y + n->rect.h)
                best = i;
        } else {
            const node_t *b = &g_nodes[n->b];

            if (b->rect.h > 0 && y == b->rect.y && x >= n->rect.x &&
                x < n->rect.x + n->rect.w)
                best = i;
        }
    }
    return best;
}

int layout_drag(int node, int x, int y)
{
    const node_t *n;

    if (node < 0 || node >= g_nnodes || g_nodes[node].kind == N_LEAF)
        return 0;
    n = &g_nodes[node];
    return set_first(node, n->kind == N_VSPLIT ? y - n->rect.y
                                                : x - n->rect.x);
}

int layout_node_child(int node, int second)
{
    if (node < 0 || node >= g_nnodes || g_nodes[node].kind == N_LEAF)
        return -1;
    return second ? g_nodes[node].b : g_nodes[node].a;
}

int layout_node_vertical(int node)
{
    return node >= 0 && node < g_nnodes && g_nodes[node].kind == N_VSPLIT;
}
