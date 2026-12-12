/*
 * panel_gpu.c - 1.1: the gpu panel. One block per card (name and driver,
 * busy bar, VRAM bar, clock, temperature and power when sysfs has them)
 * and, under it when there is room, the processes that use the GPU most
 * (fdinfo drm-* numbers, proc_t.gpu and gpu_mem).
 *
 * It asks for SYS_NEED_GPU while shown and for PROC_NEED_GPU only while
 * the process list has room, so a short gpu panel never walks fdinfo. It
 * draws from snapshot_t.sys and the process array; nothing is allocated.
 *
 * Small heights degrade in steps: full card blocks plus processes, full
 * blocks alone, one line per card, then as many card lines as fit.
 */
#define _GNU_SOURCE

#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "format.h"
#include "glyphs.h"
#include "panel.h"
#include "sysstats.h"
#include "theme.h"
#include "ui.h"

#define GPU_TOP_MAX 64          /* processes considered for the list    */
#define GPU_WHEEL   3
#define GPU_PROC_MIN 2          /* header + one row, or no list at all  */

/* Data flag while the panel can show something (see panel_stats.c). */
static unsigned shown_flag(const panel_t *p, unsigned flag)
{
    rect_t r = p->rect;

    if (r.x == 0 && r.y == 0 && r.w == 0 && r.h == 0)
        return flag;
    if (r.w < p->ops->min_w || r.h < p->ops->min_h)
        return 0;
    return flag;
}

static int gpu_count(const snapshot_t *s)
{
    return s->sys ? s->sys->ngpus : 0;
}

/* Rows of the full block of one card. */
static int card_rows(const gpu_stat_t *g)
{
    int n = 2;                          /* name, busy */

    if (g->vram_total > 0)
        n++;
    if (g->freq_mhz >= 0.0 || g->freq_max_mhz > 0.0)
        n++;
    return n;
}

static int cards_rows(const snapshot_t *s)
{
    int i, n = 0;

    for (i = 0; i < gpu_count(s); i++)
        n += card_rows(&s->sys->gpus[i]);
    return n;
}

/* Does process q belong in the list? A DRM client (gpu >= 0) or GPU
 * memory; in thread mode only the main thread stands for its process. */
static int gpu_user(const proc_t *q)
{
    if (q->tgid > 0 && q->pid != q->tgid)
        return 0;
    return q->gpu >= 0.0 ||
           (q->gpu_mem != ULLONG_MAX && q->gpu_mem > 0);
}

static unsigned long long mem_of(const proc_t *q)
{
    return q->gpu_mem == ULLONG_MAX ? 0 : q->gpu_mem;
}

/* a before b: more GPU time, then more GPU memory, then lower pid */
static int ranks_before(const proc_t *a, const proc_t *b)
{
    double ga = a->gpu < 0.0 ? -1.0 : a->gpu, gb = b->gpu < 0.0 ? -1.0 : b->gpu;

    if (ga != gb)
        return ga > gb;
    if (mem_of(a) != mem_of(b))
        return mem_of(a) > mem_of(b);
    return a->pid < b->pid;
}

/* The top `want` GPU users into top[] (indexes into s->procs); returns
 * how many, and the total number of GPU users in *all. */
static int gpu_top(const snapshot_t *s, size_t *top, int want, int *all)
{
    size_t k;
    int n = 0, total = 0;

    for (k = 0; k < s->nprocs; k++) {
        const proc_t *q = &s->procs[k];
        int j;

        if (!gpu_user(q))
            continue;
        total++;
        if (want <= 0)
            continue;
        if (n == want && !ranks_before(q, &s->procs[top[n - 1]]))
            continue;
        j = n < want ? n++ : n - 1;
        while (j > 0 && ranks_before(q, &s->procs[top[j - 1]])) {
            top[j] = top[j - 1];
            j--;
        }
        top[j] = k;
    }
    *all = total;
    return n;
}

static int gpu_pref_h(panel_t *p, const snapshot_t *s, int w)
{
    int all = 0;

    (void)p; (void)w;
    if (gpu_count(s) == 0)
        return 2;
    gpu_top(s, NULL, 0, &all);
    /* title + the cards + header and up to five processes */
    return 1 + cards_rows(s) + 1 + (all < 1 ? 1 : all > 5 ? 5 : all);
}

/*
 * SYS_NEED_GPU while shown. PROC_NEED_GPU only when the process list
 * fits under the cards: p->hidden holds the rows the cards took in the
 * last draw (0 before the first one).
 */
static unsigned gpu_needs(panel_t *p)
{
    unsigned need = shown_flag(p, SYS_NEED_GPU);
    rect_t r = p->rect;

    if (!need)
        return 0;
    if (r.w == 0 && r.h == 0)
        return need | PROC_NEED_GPU;
    if (r.h - 1 - (p->hidden > 0 ? p->hidden : 1) >= GPU_PROC_MIN)
        need |= PROC_NEED_GPU;
    return need;
}

static void rtext(int x, int y, int w, const char *t, style_t st)
{
    int tw = cv_text_width(t);

    if (w <= 0)
        return;
    if (tw > w)
        tw = w;
    cv_text(x + w - tw, y, tw, t, st);
}

static int temp_role(double c)
{
    return c >= 90.0 ? ROLE_CPU_HIGH : c >= 75.0 ? ROLE_CPU_MID : ROLE_CPU_LOW;
}

/* "58°C 16 W" with what the card has; "" when nothing. */
static void temp_power(const gpu_stat_t *g, char *buf, size_t n)
{
    size_t len = 0;

    buf[0] = '\0';
    if (g->temp >= 0.0)
        len += (size_t)snprintf(buf, n, "%.0f%sC", g->temp, glyph_degree());
    if (g->power_w >= 0.0 && len < n)
        snprintf(buf + len, n - len, "%s%.*f W", len ? "  " : "",
                 g->power_w < 10.0 ? 1 : 0, g->power_w);
}

/* "busy n/a (i915 has no sysfs figure)" */
static void busy_na(const gpu_stat_t *g, char *buf, size_t n)
{
    snprintf(buf, n, "busy n/a (%s has no sysfs figure)",
             g->driver[0] ? g->driver : "the driver");
}

/* A labelled bar: "busy [#####     ]  37%" with the figure in fw cells at
 * the right end. */
static void bar_row(int x, int y, int w, const char *label, double frac,
                    style_t st, const char *fig, int fw)
{
    style_t track = theme_style(ROLE_BAR_TRACK);
    int bar = w - 5 - fw - 1;

    cv_text(x, y, 4, label, theme_style(ROLE_LABEL));
    if (bar >= 3) {
        if (frac < 0.0)
            frac = 0.0;
        if (frac > 1.0)
            frac = 1.0;
        cv_bar(x + 5, y, bar, frac, st, 0, &track);
    } else {
        fw = w - 5;
    }
    rtext(x + w - fw, y, fw, fig, theme_style(ROLE_VALUE));
}

static void vram_text(const gpu_stat_t *g, char *buf, size_t n)
{
    char a[16], b[16];

    fmt_size(a, sizeof a, g->vram_used);
    fmt_size(b, sizeof b, g->vram_total);
    snprintf(buf, n, "%s/%s", a, b);
}

/* The full block of one card from row y; returns the rows used. */
static int draw_card(const gpu_stat_t *g, rect_t r, int y)
{
    char t[96], tp[48];
    int rows = 0, tw, nw;

    /* name (driver, card)                         58°C  16 W */
    temp_power(g, tp, sizeof tp);
    tw = tp[0] ? cv_text_width(tp) : 0;
    if (tw && tw + 8 > r.w)
        tw = 0;                         /* narrow: on the clock row */
    nw = r.w - (tw ? tw + 2 : 0);
    {
        int used = cv_text(r.x, y, nw, g->name, theme_style(ROLE_LABEL));

        snprintf(t, sizeof t, " (%s, %s)", g->driver[0] ? g->driver : "?",
                 g->card);
        if (used < nw)
            cv_text(r.x + used, y, nw - used, t, theme_style(ROLE_DIM));
    }
    if (tw)
        rtext(r.x + r.w - tw, y, tw, tp,
              theme_style(g->temp >= 0.0 ? temp_role(g->temp) : ROLE_VALUE));
    rows++;

    /* busy */
    if (g->busy >= 0.0) {
        snprintf(t, sizeof t, "%3.0f%%", g->busy);
        bar_row(r.x, y + rows, r.w, "busy", g->busy / 100.0,
                theme_style(theme_level_role(g->busy)), t, 4);
    } else {
        busy_na(g, t, sizeof t);
        cv_text(r.x, y + rows, r.w, t, theme_style(ROLE_DIM));
    }
    rows++;

    /* vram */
    if (g->vram_total > 0) {
        double f = (double)g->vram_used / (double)g->vram_total;

        vram_text(g, t, sizeof t);
        bar_row(r.x, y + rows, r.w, "vram", f, theme_style(ROLE_MEM_USED), t,
                cv_text_width(t));
        rows++;
    }

    /* clock (and temperature/power when the first row had no room) */
    if (g->freq_mhz >= 0.0 || g->freq_max_mhz > 0.0) {
        size_t len;

        if (g->freq_mhz >= 0.0 && g->freq_max_mhz > 0.0)
            len = (size_t)snprintf(t, sizeof t, "%.0f/%.0f MHz", g->freq_mhz,
                                   g->freq_max_mhz);
        else if (g->freq_mhz >= 0.0)
            len = (size_t)snprintf(t, sizeof t, "%.0f MHz", g->freq_mhz);
        else
            len = (size_t)snprintf(t, sizeof t, "max %.0f MHz",
                                   g->freq_max_mhz);
        cv_text(r.x, y + rows, 4, "clk", theme_style(ROLE_LABEL));
        cv_text(r.x + 5, y + rows, r.w - 5, t, theme_style(ROLE_VALUE));
        if (!tw && tp[0] && len < sizeof t) {
            int used = 5 + cv_text_width(t) + 2;

            if (used < r.w)
                cv_text(r.x + used, y + rows, r.w - used, tp,
                        theme_style(ROLE_VALUE));
        }
        rows++;
    }
    return rows;
}

/* One line per card: "name [bar] 37%" or "name busy n/a  1.0G/4.0G". */
static void draw_card_line(const gpu_stat_t *g, rect_t r, int y)
{
    char t[64];
    int nw = r.w / 3;

    if (nw < 6)
        nw = 6;
    if (nw > 24)
        nw = 24;
    if (nw > r.w)
        nw = r.w;
    cv_text(r.x, y, nw, g->name, theme_style(ROLE_LABEL));
    if (r.w - nw - 1 < 4)
        return;
    if (g->busy >= 0.0) {
        style_t track = theme_style(ROLE_BAR_TRACK);
        int bar = r.w - nw - 1 - 5;

        snprintf(t, sizeof t, "%3.0f%%", g->busy);
        if (bar >= 3)
            cv_bar(r.x + nw + 1, y, bar, g->busy / 100.0,
                   theme_style(theme_level_role(g->busy)), 0, &track);
        rtext(r.x + r.w - 4, y, 4, t,
              theme_style(theme_level_role(g->busy)));
    } else {
        if (g->vram_total > 0) {
            char v[32];

            vram_text(g, v, sizeof v);
            snprintf(t, sizeof t, "busy n/a  vram %s", v);
        } else {
            snprintf(t, sizeof t, "busy n/a");
        }
        cv_text(r.x + nw + 1, y, r.w - nw - 1, t, theme_style(ROLE_DIM));
    }
}

static void clamp_scroll(panel_t *p, int n)
{
    int max = n - (p->page > 0 ? p->page : 1);

    if (p->scroll > max)
        p->scroll = max;
    if (p->scroll < 0)
        p->scroll = 0;
}

static void draw_procs(panel_t *p, const snapshot_t *s, rect_t r, int y,
                       int rows)
{
    static size_t top[GPU_TOP_MAX];
    style_t dim = theme_style(ROLE_DIM), hdr = theme_style(ROLE_COL_HEADER);
    int all, n, i, want, nw;

    p->page = rows - 1;
    want = p->scroll + p->page;
    if (want > GPU_TOP_MAX)
        want = GPU_TOP_MAX;
    n = gpu_top(s, top, want, &all);
    if (all > GPU_TOP_MAX)
        all = GPU_TOP_MAX;
    p->list_y = all;                    /* rows to scroll over (info, keys) */
    clamp_scroll(p, all);

    /* header: "    PID process            GPU%   VRAM" */
    nw = r.w - 7 - 1 - 6 - 7;
    cv_fill((rect_t){ r.x, y, r.w, 1 }, ' ', hdr);
    if (nw >= 4) {
        cv_text(r.x, y, 7, "    PID", hdr);
        cv_text(r.x + 8, y, nw, getuid() == 0 || nw < 21 ? "GPU processes"
                : "GPU processes (yours)", hdr);
        rtext(r.x + r.w - 13, y, 6, "GPU%", hdr);
        rtext(r.x + r.w - 7, y, 7, "VRAM", hdr);
    } else {
        cv_text(r.x, y, r.w, "GPU processes", hdr);
    }
    y++;
    if (all == 0) {
        cv_text(r.x, y, r.w, getuid() == 0 ? "no process uses the GPU"
                : "none of your processes uses the GPU", dim);
        return;
    }
    for (i = 0; i < p->page && p->scroll + i < n; i++) {
        const proc_t *q = &s->procs[top[p->scroll + i]];
        char buf[24];

        if (nw >= 4) {
            snprintf(buf, sizeof buf, "%7d", q->pid);
            cv_text(r.x, y + i, 7, buf, theme_style(ROLE_DIM));
            cv_text(r.x + 8, y + i, nw, q->comm, theme_style(ROLE_DEFAULT));
        } else {
            cv_text(r.x, y + i, r.w - 13 > 0 ? r.w - 13 : 0, q->comm,
                    theme_style(ROLE_DEFAULT));
        }
        if (q->gpu >= 0.0)
            snprintf(buf, sizeof buf, "%5.1f", q->gpu);
        else
            snprintf(buf, sizeof buf, "-");
        rtext(r.x + r.w - 13, y + i, 6, buf,
              theme_style(q->gpu >= 0.0 ? theme_level_role(q->gpu)
                                        : ROLE_DIM));
        if (q->gpu_mem != ULLONG_MAX)
            fmt_size(buf, sizeof buf, q->gpu_mem);
        else
            snprintf(buf, sizeof buf, "-");
        rtext(r.x + r.w - 7, y + i, 7, buf, theme_style(ROLE_VALUE));
    }
}

static void gpu_draw(panel_t *p, const snapshot_t *s, rect_t r, int focused)
{
    const sysstats_t *ss = s->sys;
    int n = gpu_count(s), full, i, y = r.y;

    (void)focused;
    p->page = 0;
    p->list_y = 0;
    if (!ss) {
        char t[24];

        snprintf(t, sizeof t, "collecting%s", glyph_ellipsis());
        cv_text(r.x, r.y, r.w, t, theme_style(ROLE_DIM));
        p->hidden = 1;
        return;
    }
    if (n == 0) {
        char t[160];

        snprintf(t, sizeof t, "no GPU found in %s/class/drm", sys_root());
        cv_text(r.x, r.y, r.w, t, theme_style(ROLE_DIM));
        p->hidden = 1;
        return;
    }
    full = cards_rows(s);
    if (full <= r.h) {
        for (i = 0; i < n; i++)
            y += draw_card(&ss->gpus[i], r, y);
        p->hidden = full;
    } else {
        for (i = 0; i < n && y < r.y + r.h; i++)
            draw_card_line(&ss->gpus[i], r, y++);
        p->hidden = n;
    }
    if (r.y + r.h - y >= GPU_PROC_MIN)
        draw_procs(p, s, r, y, r.y + r.h - y);
}

static void gpu_info(panel_t *p, const snapshot_t *s, char *buf, size_t n)
{
    int ng = gpu_count(s);
    size_t len;

    buf[0] = '\0';
    if (ng == 0)
        return;
    if (ng > 1)
        snprintf(buf, n, "%d GPUs", ng);
    else if (s->sys->gpus[0].busy >= 0.0)
        snprintf(buf, n, "%.0f%% busy", s->sys->gpus[0].busy);
    else
        snprintf(buf, n, "%s", s->sys->gpus[0].driver);
    len = strlen(buf);
    if (!p->folded && p->page > 0 && p->list_y > p->page && len < n)
        snprintf(buf + len, n - len, "%sprocs %d-%d/%d", len ? " " : "",
                 p->scroll + 1, p->scroll + p->page, p->list_y);
}

static int gpu_key(panel_t *p, const snapshot_t *s, int key)
{
    int page = p->page > 0 ? p->page : 1;

    (void)s;
    switch (key) {
    case 'k': case KEY_UP:   p->scroll--; break;
    case 'j': case KEY_DOWN: p->scroll++; break;
    case KEY_PGUP:           p->scroll -= page; break;
    case KEY_PGDN:           p->scroll += page; break;
    case 'g': case KEY_HOME: p->scroll = 0; break;
    case 'G': case KEY_END:  p->scroll = p->list_y; break;
    default:                 return -1;
    }
    clamp_scroll(p, p->list_y);
    return UI_REQ_NONE;
}

static int gpu_mouse(panel_t *p, const snapshot_t *s, const term_mouse_t *m)
{
    (void)s;
    if (p->folded)
        return UI_REQ_NONE;
    if (m->button == MOUSE_WHEEL_UP)
        p->scroll -= GPU_WHEEL;
    else if (m->button == MOUSE_WHEEL_DOWN)
        p->scroll += GPU_WHEEL;
    else
        return UI_REQ_NONE;
    clamp_scroll(p, p->list_y);
    return UI_REQ_NONE;
}

const panel_ops_t PANEL_GPU = {
    "gpu", "GPU", 1, 1, 20, 2,
    gpu_pref_h, gpu_needs, gpu_draw, gpu_info, gpu_key, NULL, gpu_mouse,
    NULL,
};
