/*
 * panel_stats.c - phase 6 system panels: disk (rates per block device),
 * net (rates per interface), psi (pressure stall information), temp
 * (hwmon sensors) and cgroups (CPU and memory per cgroup). They only draw
 * what sysstats.c collected (snapshot_t.sys) and ask for it through
 * needs(); none of them allocates.
 *
 * The list panels (disk, net, temp, cgroups) scroll with the usual keys
 * and the wheel when they have more rows than room; cgroups also has a
 * selected row.
 */
#include <stdio.h>
#include <string.h>

#include "format.h"
#include "glyphs.h"
#include "panel.h"
#include "procinfo.h"
#include "sysstats.h"
#include "theme.h"
#include "ui.h"
#include "util.h"
#include "view.h"

#define WHEEL_ROWS 3

/* ------------------------------------------------------------------ */
/* shared helpers                                                      */
/* ------------------------------------------------------------------ */

/*
 * Data flag while the panel can show something: always before the first
 * layout pass (all-zero rectangle), never while it is folded or covered.
 */
static unsigned need_if_shown(const panel_t *p, unsigned flag)
{
    rect_t r = p->rect;

    if (r.x == 0 && r.y == 0 && r.w == 0 && r.h == 0)
        return flag;
    if (r.w < p->ops->min_w || r.h < p->ops->min_h)
        return 0;
    return flag;
}

static void dim_text(rect_t r, int y, const char *msg)
{
    cv_text(r.x, y, r.w, msg, theme_style(ROLE_DIM));
}

static const char *collecting(void)
{
    static char buf[24];

    snprintf(buf, sizeof buf, "collecting%s", glyph_ellipsis());
    return buf;
}

/* Right-aligned text in [x, x+w). */
static void rtext(int x, int y, int w, const char *t, style_t st)
{
    int tw = cv_text_width(t);

    if (w <= 0)
        return;
    if (tw > w)
        tw = w;
    cv_text(x + w - tw, y, tw, t, st);
}

/* Longest name among n entries of size stride, clamped to [lo, hi]. */
static int name_w(const char *first, size_t stride, int n, int lo, int hi)
{
    int i, w = lo;

    for (i = 0; i < n; i++) {
        int k = cv_text_width(first + (size_t)i * stride);
        if (k > w)
            w = k;
    }
    return w > hi ? hi : w;
}

static int clampi(int v, int lo, int hi)
{
    if (v > hi)
        v = hi;
    return v < lo ? lo : v;
}

/* Keep p->scroll inside [0, n - page]. */
static void clamp_scroll(panel_t *p, int n)
{
    int page = p->page > 0 ? p->page : 1;

    p->scroll = clampi(p->scroll, 0, n - page > 0 ? n - page : 0);
}

/* Scrolling keys of the list panels: -1 when the key is not one. */
static int scroll_key(panel_t *p, int key, int n)
{
    int page = p->page > 0 ? p->page : 1;

    switch (key) {
    case 'k': case KEY_UP:   p->scroll--; break;
    case 'j': case KEY_DOWN: p->scroll++; break;
    case KEY_PGUP:           p->scroll -= page; break;
    case KEY_PGDN:           p->scroll += page; break;
    case 'g': case KEY_HOME: p->scroll = 0; break;
    case 'G': case KEY_END:  p->scroll = n; break;
    default:                 return -1;
    }
    clamp_scroll(p, n);
    return UI_REQ_NONE;
}

static int scroll_mouse(panel_t *p, const term_mouse_t *m, int n)
{
    if (p->folded)
        return UI_REQ_NONE;
    if (m->button == MOUSE_WHEEL_UP)
        p->scroll -= WHEEL_ROWS;
    else if (m->button == MOUSE_WHEEL_DOWN)
        p->scroll += WHEEL_ROWS;
    else
        return UI_REQ_NONE;
    clamp_scroll(p, n);
    return UI_REQ_NONE;
}

/*
 * Lay out a list of n rows under an optional header row in r: sets
 * p->page (rows for items), p->list_y and clamps p->scroll. Returns 1 if
 * the header row fits (r.h >= 2), and draws it from hdr when given.
 */
static int list_frame(panel_t *p, rect_t r, int n)
{
    int hdr = r.h >= 2;

    p->list_y = r.y + hdr;
    p->page = r.h - hdr;
    clamp_scroll(p, n);
    return hdr;
}

/*
 * Append " 3-8/12" to the title info when the list has more rows than
 * fit (first and last shown, total), so hidden rows are never silent.
 */
static void range_info(const panel_t *p, int n, char *buf, size_t cap)
{
    size_t len = strlen(buf);

    if (p->folded || p->page <= 0 || n <= p->page || len >= cap)
        return;
    snprintf(buf + len, cap - len, "%s%d-%d/%d", len ? " " : "",
             p->scroll + 1, p->scroll + p->page, n);
}

/* "list, n" pref_h: title + header + rows (at least one). */
static int list_pref_h(int n)
{
    return 2 + (n > 0 ? n : 1);
}

/* ------------------------------------------------------------------ */
/* disk                                                                */
/* ------------------------------------------------------------------ */

static int disk_count(const snapshot_t *s)
{
    return s->sys ? s->sys->ndisks : 0;
}

static int disk_pref_h(panel_t *p, const snapshot_t *s, int w)
{
    (void)p; (void)w;
    return list_pref_h(disk_count(s));
}

static unsigned disk_needs(panel_t *p)
{
    return need_if_shown(p, SYS_NEED_DISK);
}

/*
 * Columns, from the most to the least important: name, read/s, write/s,
 * util% (always) and then, if the width allows, the util bar and IOPS.
 */
static void disk_draw(panel_t *p, const snapshot_t *s, rect_t r, int focused)
{
    const sysstats_t *ss = s->sys;
    int n = disk_count(s), nw, iops, bar, i, x;
    style_t lab = theme_style(ROLE_DIM);
    style_t track = theme_style(ROLE_BAR_TRACK);

    (void)focused;
    if (!ss) {
        dim_text(r, r.y, collecting());
        return;
    }
    if (n == 0) {
        dim_text(r, r.y, "no disks");
        return;
    }
    nw = name_w(ss->disks[0].name, sizeof ss->disks[0], n, 4, 12);
    if (nw > r.w - 12)
        nw = clampi(r.w - 12, 3, nw);
    /* name read write [iops] [bar] util */
    iops = r.w >= nw + 1 + 6 + 6 + 6 + 5 + 8;
    bar = r.w - (nw + 1 + 6 + 6 + (iops ? 6 : 0) + 5 + 1);
    if (bar < 4)
        bar = 0;

    if (list_frame(p, r, n)) {
        x = r.x;
        cv_text(x, r.y, nw, "disk", lab);
        x += nw + 1;
        rtext(x, r.y, 6, "read", lab);
        x += 6;
        rtext(x, r.y, 6, "write", lab);
        x += 6;
        if (iops) {
            rtext(x, r.y, 6, "iops", lab);
            x += 6;
        }
        rtext(r.x + r.w - 5, r.y, 5, "util", lab);
    }
    for (i = 0; i < p->page && p->scroll + i < n; i++) {
        const disk_stat_t *d = &ss->disks[p->scroll + i];
        int y = p->list_y + i;
        char buf[16];
        double u = d->util;

        x = r.x;
        cv_text(x, y, nw, d->name, theme_style(ROLE_DEFAULT));
        x += nw + 1;
        fmt_rate(buf, sizeof buf, d->rd_bps);
        rtext(x, y, 6, buf, theme_style(ROLE_RX));
        x += 6;
        fmt_rate(buf, sizeof buf, d->wr_bps);
        rtext(x, y, 6, buf, theme_style(ROLE_TX));
        x += 6;
        if (iops) {
            double io = d->rd_iops + d->wr_iops;

            if (d->rd_iops < 0.0)
                snprintf(buf, sizeof buf, "-");
            else if (io >= 9999.5)
                snprintf(buf, sizeof buf, "%.0fk", io / 1000.0);
            else
                snprintf(buf, sizeof buf, "%.0f", io);
            rtext(x, y, 6, buf, theme_style(ROLE_VALUE));
            x += 6;
        }
        if (u > 100.0)
            u = 100.0;
        if (bar > 0)
            cv_bar(x + 1, y, bar, u > 0.0 ? u / 100.0 : 0.0,
                   theme_style(theme_level_role(u)), 1, &track);
        if (u < 0.0)
            snprintf(buf, sizeof buf, "-");
        else
            snprintf(buf, sizeof buf, "%3.0f%%", u);
        rtext(r.x + r.w - 5, y, 5, buf, theme_style(u < 0.0 ? ROLE_DIM
                                                  : theme_level_role(u)));
    }
}

static void disk_info(panel_t *p, const snapshot_t *s, char *buf, size_t n)
{
    const sysstats_t *ss = s->sys;
    double rd = 0.0, wr = 0.0;
    char a[16], b[16];
    int i;

    buf[0] = '\0';
    if (!ss || ss->ndisks == 0)
        return;
    for (i = 0; i < ss->ndisks; i++) {
        if (ss->disks[i].rd_bps < 0.0) {
            snprintf(buf, n, "%s", collecting());
            return;
        }
        rd += ss->disks[i].rd_bps;
        wr += ss->disks[i].wr_bps;
    }
    fmt_rate(a, sizeof a, rd);
    fmt_rate(b, sizeof b, wr);
    snprintf(buf, n, "r %s/s w %s/s", a, b);
    range_info(p, ss->ndisks, buf, n);
}

static int disk_key(panel_t *p, const snapshot_t *s, int key)
{
    return scroll_key(p, key, disk_count(s));
}

static int disk_mouse(panel_t *p, const snapshot_t *s, const term_mouse_t *m)
{
    return scroll_mouse(p, m, disk_count(s));
}

const panel_ops_t PANEL_DISK = {
    "disk", "Disks", 1, 1, 20, 2,
    disk_pref_h, disk_needs, disk_draw, disk_info, disk_key, NULL,
    disk_mouse, NULL,
};

/* ------------------------------------------------------------------ */
/* net                                                                 */
/* ------------------------------------------------------------------ */

#define NET_PEAK_FLOOR 4096.0   /* B/s: idle links stay near empty      */
#define NET_PEAK_DECAY 0.9      /* per refresh, toward the current top  */

static int net_count(const snapshot_t *s)
{
    return s->sys ? s->sys->nnets : 0;
}

static int net_pref_h(panel_t *p, const snapshot_t *s, int w)
{
    (void)p; (void)w;
    return list_pref_h(net_count(s));
}

static unsigned net_needs(panel_t *p)
{
    return need_if_shown(p, SYS_NEED_NET);
}

static int is_lo(const net_stat_t *n)
{
    return strcmp(n->name, "lo") == 0;
}

/*
 * The bars share one scale: the highest rate of any interface but lo,
 * decaying slowly so a burst stays readable for a while. It moves once
 * per snapshot (uptime changes), not per draw.
 */
static double net_scale(panel_t *p, const snapshot_t *s)
{
    const sysstats_t *ss = s->sys;
    double top = 0.0;
    int i;

    if (p->peak_t != s->uptime) {
        for (i = 0; i < ss->nnets; i++) {
            const net_stat_t *n = &ss->nets[i];

            if (is_lo(n))
                continue;
            if (n->rx_bps > top)
                top = n->rx_bps;
            if (n->tx_bps > top)
                top = n->tx_bps;
        }
        p->peak *= NET_PEAK_DECAY;
        if (top > p->peak)
            p->peak = top;
        p->peak_t = s->uptime;
    }
    return p->peak > NET_PEAK_FLOOR ? p->peak : NET_PEAK_FLOOR;
}

static void net_draw(panel_t *p, const snapshot_t *s, rect_t r, int focused)
{
    const sysstats_t *ss = s->sys;
    int n = net_count(s), nw, badge, bar, i, x;
    style_t dim = theme_style(ROLE_DIM), track = theme_style(ROLE_BAR_TRACK);
    double scale;

    (void)focused;
    if (!ss) {
        dim_text(r, r.y, collecting());
        return;
    }
    if (n == 0) {
        dim_text(r, r.y, "no interfaces");
        return;
    }
    scale = net_scale(p, s);
    nw = name_w(ss->nets[0].name, sizeof ss->nets[0], n, 5, 12);
    if (nw > r.w - 14)
        nw = clampi(r.w - 14, 3, nw);
    /* name [state] rx [bar] tx [bar] */
    badge = r.w >= nw + 1 + 4 + 1 + 6 + 1 + 6;
    bar = (r.w - (nw + 1 + (badge ? 5 : 0) + 7 + 1 + 7)) / 2;
    if (bar < 3)
        bar = 0;

    if (list_frame(p, r, n)) {
        x = r.x;
        cv_text(x, r.y, nw, "iface", dim);
        x += nw + 1;
        if (badge) {
            cv_text(x, r.y, 4, "link", dim);
            x += 5;
        }
        rtext(x, r.y, 6, "rx/s", dim);
        x += 6 + 1 + (bar ? bar + 1 : 0);
        rtext(x, r.y, 6, "tx/s", dim);
    }
    for (i = 0; i < p->page && p->scroll + i < n; i++) {
        const net_stat_t *ni = &ss->nets[p->scroll + i];
        int y = p->list_y + i, lo = is_lo(ni);
        style_t rx = theme_style(lo ? ROLE_DIM : ROLE_RX);
        style_t tx = theme_style(lo ? ROLE_DIM : ROLE_TX);
        char buf[16];

        x = r.x;
        cv_text(x, y, nw, ni->name, lo ? dim : theme_style(ROLE_DEFAULT));
        x += nw + 1;
        if (badge) {
            if (lo)
                cv_text(x, y, 4, ni->up == 0 ? "down" : "up", dim);
            else if (ni->up > 0)
                cv_text(x, y, 4, "up", theme_style(ROLE_LINK_UP));
            else if (ni->up == 0)
                cv_text(x, y, 4, "down", theme_style(ROLE_LINK_DOWN));
            else
                cv_text(x, y, 4, "?", dim);
            x += 5;
        }
        fmt_rate(buf, sizeof buf, ni->rx_bps);
        rtext(x, y, 6, buf, rx);
        x += 7;
        if (bar) {
            cv_bar(x, y, bar, ni->rx_bps > 0.0 ? ni->rx_bps / scale : 0.0,
                   rx, 0, &track);
            x += bar + 1;
        }
        fmt_rate(buf, sizeof buf, ni->tx_bps);
        rtext(x, y, 6, buf, tx);
        x += 7;
        if (bar)
            cv_bar(x, y, bar, ni->tx_bps > 0.0 ? ni->tx_bps / scale : 0.0,
                   tx, 0, &track);
    }
}

static void net_info(panel_t *p, const snapshot_t *s, char *buf, size_t n)
{
    const sysstats_t *ss = s->sys;
    double rx = 0.0, tx = 0.0;
    char a[16], b[16];
    int i;

    buf[0] = '\0';
    if (!ss || ss->nnets == 0)
        return;
    for (i = 0; i < ss->nnets; i++) {
        if (is_lo(&ss->nets[i]))
            continue;
        if (ss->nets[i].rx_bps < 0.0) {
            snprintf(buf, n, "%s", collecting());
            return;
        }
        rx += ss->nets[i].rx_bps;
        tx += ss->nets[i].tx_bps;
    }
    fmt_rate(a, sizeof a, rx);
    fmt_rate(b, sizeof b, tx);
    snprintf(buf, n, "rx %s/s tx %s/s", a, b);
    range_info(p, ss->nnets, buf, n);
}

static int net_key(panel_t *p, const snapshot_t *s, int key)
{
    return scroll_key(p, key, net_count(s));
}

static int net_mouse(panel_t *p, const snapshot_t *s, const term_mouse_t *m)
{
    return scroll_mouse(p, m, net_count(s));
}

const panel_ops_t PANEL_NET = {
    "net", "Network", 1, 1, 20, 2,
    net_pref_h, net_needs, net_draw, net_info, net_key, NULL, net_mouse,
    NULL,
};

/* ------------------------------------------------------------------ */
/* psi                                                                 */
/* ------------------------------------------------------------------ */

/* PSI is meaningful well below CPU-style thresholds: 5% of the time
 * stalled is already felt. */
static int psi_role(double v)
{
    if (v >= 25.0)
        return ROLE_CPU_HIGH;
    if (v >= 5.0)
        return ROLE_CPU_MID;
    return ROLE_CPU_LOW;
}

static const psi_t *psi_get(const sysstats_t *ss, int i)
{
    return i == 0 ? &ss->psi_cpu : i == 1 ? &ss->psi_mem : &ss->psi_io;
}

static const char *const PSI_NAMES[3] = { "cpu", "memory", "io" };

/* The cpu "full" line only exists on newer kernels and is 0 at the
 * system level; show it only when it says something. */
static int psi_has_full(const psi_t *ps, int i)
{
    if (!ps->have)
        return 0;
    if (i != 0)
        return 1;
    return ps->full10 > 0.0 || ps->full60 > 0.0 || ps->full300 > 0.0;
}

/* Rows: header + some per resource + full where present. */
static int psi_rows(const snapshot_t *s, int with_full)
{
    int i, n = 0;

    if (!s->sys)
        return 1;
    for (i = 0; i < 3; i++) {
        const psi_t *ps = psi_get(s->sys, i);

        if (ps->have)
            n += 1 + (with_full && psi_has_full(ps, i));
    }
    return n;
}

static int psi_pref_h(panel_t *p, const snapshot_t *s, int w)
{
    int n = psi_rows(s, 1);

    (void)p; (void)w;
    return 2 + (n > 0 ? n : 1);
}

static unsigned psi_needs(panel_t *p)
{
    return need_if_shown(p, SYS_NEED_PSI);
}

/* label kind [bar] avg10 [avg60 [avg300]] */
static void psi_line(rect_t r, int y, const char *label, const char *kind,
                     double v10, double v60, double v300, int nums)
{
    style_t track = theme_style(ROLE_BAR_TRACK), st = theme_style(psi_role(v10));
    int bar = r.w - 7 - 5 - 7 * nums - 1;
    char buf[16];

    cv_text(r.x, y, 6, label, theme_style(ROLE_LABEL));
    cv_text(r.x + 7, y, 4, kind, theme_style(ROLE_DIM));
    if (bar >= 3)
        cv_bar(r.x + 12, y, bar, v10 / 100.0, st, 0, &track);
    snprintf(buf, sizeof buf, "%.1f%%", v10);
    rtext(r.x + r.w - 7 * nums, y, 7, buf, st);
    if (nums >= 2) {
        snprintf(buf, sizeof buf, "%.1f", v60);
        rtext(r.x + r.w - 7 * (nums - 1), y, 7, buf,
              theme_style(ROLE_VALUE));
    }
    if (nums >= 3) {
        snprintf(buf, sizeof buf, "%.1f", v300);
        rtext(r.x + r.w - 7, y, 7, buf, theme_style(ROLE_VALUE));
    }
}

static void psi_draw(panel_t *p, const snapshot_t *s, rect_t r, int focused)
{
    const sysstats_t *ss = s->sys;
    int full, hdr, nums, i, y;

    (void)p; (void)focused;
    if (!ss) {
        dim_text(r, r.y, collecting());
        return;
    }
    if (psi_rows(s, 0) == 0) {
        if (r.w >= 46 || r.h < 2) {
            dim_text(r, r.y, "PSI not available (kernel without CONFIG_PSI)");
        } else {
            dim_text(r, r.y, "PSI not available");
            dim_text(r, r.y + 1, "(kernel without CONFIG_PSI)");
        }
        return;
    }
    /* short of rows: drop the full rows first, then the header */
    full = r.h >= psi_rows(s, 1);
    hdr = r.h >= psi_rows(s, full) + 1;
    nums = r.w >= 7 + 5 + 3 * 7 + 4 ? 3 : r.w >= 7 + 5 + 2 * 7 + 4 ? 2 : 1;
    y = r.y;
    if (hdr) {
        style_t dim = theme_style(ROLE_DIM);

        rtext(r.x + r.w - 7 * nums, y, 7, "avg10", dim);
        if (nums >= 2)
            rtext(r.x + r.w - 7 * (nums - 1), y, 7, "60s", dim);
        if (nums >= 3)
            rtext(r.x + r.w - 7, y, 7, "300s", dim);
        y++;
    }
    for (i = 0; i < 3 && y < r.y + r.h; i++) {
        const psi_t *ps = psi_get(ss, i);

        if (!ps->have)
            continue;
        psi_line(r, y++, PSI_NAMES[i], "some", ps->some10, ps->some60,
                 ps->some300, nums);
        if (full && psi_has_full(ps, i) && y < r.y + r.h)
            psi_line(r, y++, "", "full", ps->full10, ps->full60,
                     ps->full300, nums);
    }
}

static void psi_info(panel_t *p, const snapshot_t *s, char *buf, size_t n)
{
    (void)p;
    buf[0] = '\0';
    if (s->sys && psi_rows(s, 0) > 0)
        snprintf(buf, n, "%% of time stalled");
}

const panel_ops_t PANEL_PSI = {
    "psi", "Pressure", 0, 1, 20, 2,
    psi_pref_h, psi_needs, psi_draw, psi_info, NULL, NULL, NULL, NULL,
};

/* ------------------------------------------------------------------ */
/* temp                                                                */
/* ------------------------------------------------------------------ */

#define TEMP_HIGH_DEFAULT 80.0
#define TEMP_CRIT_DEFAULT 95.0

static int temp_count(const snapshot_t *s)
{
    return s->sys ? s->sys->ntemps : 0;
}

static void temp_limits(const temp_stat_t *t, double *high, double *crit)
{
    *crit = t->crit > 0.0 ? t->crit : TEMP_CRIT_DEFAULT;
    *high = t->high > 0.0 ? t->high : *crit - 15.0;
    if (*high <= 0.0 || *high > *crit)
        *high = TEMP_HIGH_DEFAULT < *crit ? TEMP_HIGH_DEFAULT : *crit;
}

static int temp_role(const temp_stat_t *t)
{
    double high, crit;

    temp_limits(t, &high, &crit);
    if (t->celsius >= crit)
        return ROLE_STATE_BAD;
    if (t->celsius >= high)
        return ROLE_CPU_HIGH;
    if (t->celsius >= high - 15.0)
        return ROLE_CPU_MID;
    return ROLE_CPU_LOW;
}

static int temp_pref_h(panel_t *p, const snapshot_t *s, int w)
{
    int n = temp_count(s);

    (void)p; (void)w;
    return 1 + (n > 0 ? n : 1);     /* no header row */
}

static unsigned temp_needs(panel_t *p)
{
    return need_if_shown(p, SYS_NEED_TEMP);
}

static void temp_draw(panel_t *p, const snapshot_t *s, rect_t r, int focused)
{
    const sysstats_t *ss = s->sys;
    int n = temp_count(s), cw, bar, i;
    style_t track = theme_style(ROLE_BAR_TRACK);

    (void)focused;
    if (!ss) {
        dim_text(r, r.y, collecting());
        return;
    }
    if (n == 0) {
        dim_text(r, r.y, "no sensors");
        return;
    }
    p->list_y = r.y;
    p->page = r.h;
    clamp_scroll(p, n);
    cw = name_w(ss->temps[0].chip, sizeof ss->temps[0], n, 4, 10);
    if (r.w < 34)
        cw = 0;                     /* narrow: the label alone */
    bar = r.w >= 40 ? (r.w - 8) / 3 : 0;
    if (bar > 20)
        bar = 20;
    for (i = 0; i < p->page && p->scroll + i < n; i++) {
        const temp_stat_t *t = &ss->temps[p->scroll + i];
        int y = r.y + i, x = r.x, role = temp_role(t);
        int lw = r.w - 7 - (bar ? bar + 1 : 0) - (cw ? cw + 1 : 0);
        double high, crit;
        char buf[24];

        if (cw) {
            cv_text(x, y, cw, t->chip, theme_style(ROLE_DIM));
            x += cw + 1;
        }
        cv_text(x, y, lw, t->label, theme_style(ROLE_DEFAULT));
        if (bar) {
            temp_limits(t, &high, &crit);
            cv_bar(r.x + r.w - 7 - bar, y, bar,
                   t->celsius > 0.0 ? t->celsius / crit : 0.0,
                   theme_style(role), 0, &track);
        }
        snprintf(buf, sizeof buf, "%.0f%sC", t->celsius, glyph_degree());
        rtext(r.x + r.w - 6, y, 6, buf, theme_style(role));
    }
}

static void temp_info(panel_t *p, const snapshot_t *s, char *buf, size_t n)
{
    const sysstats_t *ss = s->sys;
    double top = 0.0;
    int i;

    buf[0] = '\0';
    if (!ss || ss->ntemps == 0)
        return;
    for (i = 0; i < ss->ntemps; i++)
        if (i == 0 || ss->temps[i].celsius > top)
            top = ss->temps[i].celsius;
    snprintf(buf, n, "max %.0f%sC", top, glyph_degree());
    range_info(p, ss->ntemps, buf, n);
}

static int temp_key(panel_t *p, const snapshot_t *s, int key)
{
    return scroll_key(p, key, temp_count(s));
}

static int temp_mouse(panel_t *p, const snapshot_t *s, const term_mouse_t *m)
{
    return scroll_mouse(p, m, temp_count(s));
}

const panel_ops_t PANEL_TEMP = {
    "temp", "Temperatures", 1, 1, 16, 2,
    temp_pref_h, temp_needs, temp_draw, temp_info, temp_key, NULL,
    temp_mouse, NULL,
};

/* ------------------------------------------------------------------ */
/* cgroups                                                             */
/* ------------------------------------------------------------------ */

static int cg_count(const snapshot_t *s)
{
    return s->sys ? s->sys->ncgroups : 0;
}

/* Row of the selected cgroup: by name, so it follows its cgroup across
 * re-sorts; the first row when the name is gone. */
static int cg_sel(const panel_t *p, const snapshot_t *s)
{
    int i, n = cg_count(s);

    for (i = 0; i < n; i++)
        if (strcmp(s->sys->cgroups[i].name, p->sel_name) == 0)
            return i;
    return n > 0 ? 0 : -1;
}

static void cg_select(panel_t *p, const snapshot_t *s, int i)
{
    int n = cg_count(s), page = p->page > 0 ? p->page : 1;

    if (n == 0)
        return;
    i = clampi(i, 0, n - 1);
    snprintf(p->sel_name, sizeof p->sel_name, "%s", s->sys->cgroups[i].name);
    if (i < p->scroll)
        p->scroll = i;
    if (i >= p->scroll + page)
        p->scroll = i - page + 1;
    clamp_scroll(p, n);
}

static int cg_pref_h(panel_t *p, const snapshot_t *s, int w)
{
    (void)p; (void)w;
    return list_pref_h(cg_count(s));
}

static unsigned cg_needs(panel_t *p)
{
    unsigned f = need_if_shown(p, SYS_NEED_CGROUPS);

    return f ? f | PROC_NEED_CGROUP : 0;
}

static void cg_draw(panel_t *p, const snapshot_t *s, rect_t r, int focused)
{
    const sysstats_t *ss = s->sys;
    int n = cg_count(s), sel, i, nw, wide;
    style_t dim = theme_style(ROLE_DIM);

    if (!ss) {
        dim_text(r, r.y, collecting());
        return;
    }
    if (n == 0) {
        dim_text(r, r.y, "no cgroup data");
        return;
    }
    /* name ... procs cpu% rss */
    wide = r.w >= 34;
    nw = r.w - (wide ? 6 : 0) - 7 - 7;
    if (nw < 4)
        nw = 4;
    if (list_frame(p, r, n)) {
        cv_text(r.x, r.y, nw, "cgroup", dim);
        if (wide)
            rtext(r.x + nw, r.y, 6, "procs", dim);
        rtext(r.x + r.w - 14, r.y, 7, "cpu%", dim);
        rtext(r.x + r.w - 7, r.y, 7, "rss", dim);
    }
    sel = cg_sel(p, s);
    if (sel >= 0 && (sel < p->scroll || sel >= p->scroll + p->page))
        cg_select(p, s, sel);       /* keep it on screen after a resize */
    for (i = 0; i < p->page && p->scroll + i < n; i++) {
        const cg_stat_t *c = &ss->cgroups[p->scroll + i];
        int y = p->list_y + i;
        char buf[24];

        const char *label = c->label[0] ? c->label : c->name;

        cv_text(r.x, y, nw - 1, label, theme_style(ROLE_DEFAULT));
        if (wide) {
            snprintf(buf, sizeof buf, "%d", c->nprocs);
            rtext(r.x + nw, y, 6, buf, theme_style(ROLE_VALUE));
        }
        snprintf(buf, sizeof buf, "%.1f", c->cpu);
        rtext(r.x + r.w - 14, y, 7, buf,
              theme_style(theme_level_role(c->cpu)));
        fmt_size(buf, sizeof buf, c->rss);
        rtext(r.x + r.w - 7, y, 7, buf, theme_style(ROLE_MEM_USED));
        if (p->scroll + i == sel)
            cv_restyle((rect_t){ r.x, y, r.w, 1 },
                       theme_style(focused ? ROLE_SELECTION
                                           : ROLE_SELECTION_DIM));
    }
}

static void cg_info(panel_t *p, const snapshot_t *s, char *buf, size_t n)
{
    int c = cg_count(s);

    buf[0] = '\0';
    if (c > 0 && c <= p->page)
        snprintf(buf, n, "%d cgroup%s", c, c == 1 ? "" : "s");
    else
        range_info(p, c, buf, n);
}

static int cg_key(panel_t *p, const snapshot_t *s, int key)
{
    int sel = cg_sel(p, s), page = p->page > 0 ? p->page : 1;

    switch (key) {
    case 'k': case KEY_UP:   cg_select(p, s, sel - 1); break;
    case 'j': case KEY_DOWN: cg_select(p, s, sel + 1); break;
    case KEY_PGUP:           cg_select(p, s, sel - page); break;
    case KEY_PGDN:           cg_select(p, s, sel + page); break;
    case 'g': case KEY_HOME: cg_select(p, s, 0); break;
    case 'G': case KEY_END:  cg_select(p, s, cg_count(s) - 1); break;
    default:                 return -1;
    }
    return UI_REQ_NONE;
}

static int cg_mouse(panel_t *p, const snapshot_t *s, const term_mouse_t *m)
{
    if (p->folded)
        return UI_REQ_NONE;
    if (m->button == MOUSE_WHEEL_UP || m->button == MOUSE_WHEEL_DOWN) {
        cg_select(p, s, cg_sel(p, s) +
                  (m->button == MOUSE_WHEEL_UP ? -WHEEL_ROWS : WHEEL_ROWS));
        return UI_REQ_NONE;
    }
    if (m->button == MOUSE_LEFT && m->press && m->y >= p->list_y &&
        m->y < p->list_y + p->page &&
        p->scroll + (m->y - p->list_y) < cg_count(s)) {
        static double last_t;
        static char last[sizeof p->sel_name];
        int i = p->scroll + (m->y - p->list_y);
        double now = mono();

        cg_select(p, s, i);
        /* double click = Enter, as in the process list */
        if (last[0] && strcmp(last, p->sel_name) == 0 &&
            now - last_t < DOUBLE_CLICK_S) {
            last[0] = '\0';
            cgroups_enter(p, s);
        } else {
            snprintf(last, sizeof last, "%s", p->sel_name);
            last_t = now;
        }
    }
    return UI_REQ_NONE;
}

/*
 * Enter on a cgroup narrows the process list to it and its children
 * (view_set_cgroup()); Enter on the cgroup that is already the filter
 * shows every process again. Esc in the list clears it too.
 */
void cgroups_enter(panel_t *p, const snapshot_t *s)
{
    int sel = cg_sel(p, s);
    const char *name;

    if (sel < 0) {
        ui_message("no cgroup to show");
        return;
    }
    name = s->sys->cgroups[sel].name;
    if (strcmp(name, "(none)") == 0) {
        ui_message("those processes have no cgroup to filter by");
        return;
    }
    /* the panel keeps names cut to its field; filter by the full path of
     * a process in that cgroup */
    if (strlen(name) + 1 >= sizeof s->sys->cgroups[sel].name) {
        size_t i, n = strlen(name);

        for (i = 0; i < s->nprocs; i++) {
            const char *full = cgroup_get(s->procs[i].pid,
                                          s->procs[i].starttime);

            if (full && strncmp(full, name, n) == 0) {
                name = full;
                break;
            }
        }
    }
    if (strcmp(view_cgroup(), name) == 0) {
        ui_set_cgroup(s, "");
        ui_message("cgroup filter cleared");
        return;
    }
    ui_set_cgroup(s, name);
    ui_message("cgroup: %s (%d process%s; Esc in the list shows all)", name,
               s->sys->cgroups[sel].nprocs,
               s->sys->cgroups[sel].nprocs == 1 ? "" : "es");
}

const panel_ops_t PANEL_CGROUPS = {
    "cgroups", "Cgroups", 1, 1, 24, 2,
    cg_pref_h, cg_needs, cg_draw, cg_info, cg_key, NULL, cg_mouse, NULL,
};
