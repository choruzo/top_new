/*
 * panel_watch.c - the watched processes (w, -p, --watch-name): one block
 * per entry with its name, pid, state and sparklines of CPU, RSS, threads
 * and open descriptors from the watch.c ring buffers. Blocks shrink to fit
 * the rectangle: four metric lines, two lines of two metrics when wide,
 * fewer metrics, and finally one line per process with only the CPU
 * sparkline. Exited processes stay greyed until forgotten (Del).
 *
 * Moving the selection here (keys or a click) also selects that process
 * in the process list.
 */
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "format.h"
#include "glyphs.h"
#include "panel.h"
#include "term.h"
#include "theme.h"
#include "ui.h"
#include "watch.h"

#define LABEL_W 4               /* "CPU " */
#define VALUE_W 7               /* " 12.3%", "  1.2G" */
#define WIDE_W  64              /* two metrics per line from this width */

static const char *const LABELS[WATCH_NMETRICS] = { "CPU", "RSS", "THR", "FDS" };

static int sel_entry(const panel_t *p)
{
    int i, n = watch_count();

    for (i = 0; i < n; i++)
        if (watch_get(i)->pid == p->sel_pid)
            return i;
    return n > 0 ? 0 : -1;
}

static void value_text(const watch_t *w, int m, char *buf, size_t n)
{
    double v;

    if (w->count == 0) {
        snprintf(buf, n, "-");
        return;
    }
    v = watch_value(w, m, w->count - 1);
    switch (m) {
    case WATCH_CPU:
        snprintf(buf, n, "%.1f%%", v);
        break;
    case WATCH_RSS:
        fmt_size(buf, n, v > 0 ? (unsigned long long)v : 0ULL);
        break;
    default:
        if (v < 0)
            snprintf(buf, n, "?");
        else
            snprintf(buf, n, "%.0f", v);
        break;
    }
}

/*
 * Sparkline of the newest w samples, right-aligned in [x, x+w). CPU is
 * drawn from 0 (with a 5% floor so idle noise stays low); the others from
 * the window's minimum, with a minimum range, so a slow leak shows.
 */
static void sparkline(int x, int y, int w, const watch_t *wt, int m,
                      style_t st)
{
    int k0, k, nshow;
    double lo = 0.0, hi = 0.0;

    if (w <= 0 || wt->count == 0)
        return;
    nshow = wt->count < w ? wt->count : w;
    k0 = wt->count - nshow;
    for (k = k0; k < wt->count; k++) {
        double v = watch_value(wt, m, k);

        if (k == k0 || v > hi)
            hi = v;
        if (k == k0 || v < lo)
            lo = v;
    }
    if (m == WATCH_CPU) {
        lo = 0.0;
        if (hi < 5.0)
            hi = 5.0;
    } else {
        double floor_range = m == WATCH_RSS ? hi * 0.05 + 1.0
                           : m == WATCH_THREADS ? 4.0 : 8.0;

        if (lo < 0.0)
            lo = 0.0;
        if (hi - lo < floor_range)
            hi = lo + floor_range;
    }
    for (k = k0; k < wt->count; k++) {
        double v = watch_value(wt, m, k);
        int level;

        if (v < 0.0)                            /* unreadable sample */
            continue;
        /* an idle sample still gets the lowest block, dimmed, so the
         * history shows as a line rather than as nothing */
        if (m == WATCH_CPU && v <= 0.0) {
            cv_put(x + w - nshow + (k - k0), y, glyph_spark(1),
                   theme_style(ROLE_DIM));
            continue;
        }
        level = 1 + (int)((v - lo) / (hi - lo) * 7.0 + 0.5);
        if (level > 8)
            level = 8;
        cv_put(x + w - nshow + (k - k0), y, glyph_spark(level), st);
    }
}

static int metric_role(const watch_t *w, int m)
{
    switch (m) {
    case WATCH_CPU:
        return theme_level_role(w->count ? watch_value(w, m, w->count - 1)
                                         : 0.0);
    case WATCH_RSS:     return ROLE_MEM_USED;
    case WATCH_THREADS: return ROLE_LABEL;
    default:            return ROLE_STATE_STOP;
    }
}

/* "CPU ▁▂▃▅▇  12.3%" in [x, x+w). */
static void metric(int x, int y, int w, const watch_t *wt, int m, int dead)
{
    char val[24];
    int vw, sw;
    style_t dim = theme_style(ROLE_DIM);

    if (w < LABEL_W + 2)
        return;
    cv_text(x, y, LABEL_W, LABELS[m], dead ? dim : theme_style(ROLE_LABEL));
    value_text(wt, m, val, sizeof val);
    vw = cv_text_width(val);
    if (vw > VALUE_W)
        vw = VALUE_W;
    sw = w - LABEL_W - 1 - VALUE_W;
    if (sw >= 3)
        sparkline(x + LABEL_W, y, sw, wt, m,
                  dead ? dim : theme_style(metric_role(wt, m)));
    cv_text(x + w - vw, y, vw, val, dead ? dim : theme_style(ROLE_VALUE));
}

/* Name, pid and state; with one line per process also the CPU sparkline. */
static void header_line(rect_t r, int y, const watch_t *wt, int with_spark,
                        int selected, int focused)
{
    char pid[24], state[48];
    int x = r.x, dead = !wt->alive, xmax = r.x + r.w;
    style_t dim = theme_style(ROLE_DIM);

    snprintf(pid, sizeof pid, "%d", wt->pid);
    if (dead) {
        struct tm tmv;

        if (wt->died && localtime_r(&wt->died, &tmv))
            strftime(state, sizeof state, "exited at %H:%M:%S", &tmv);
        else
            snprintf(state, sizeof state, "exited");
    } else {
        snprintf(state, sizeof state, "alive");
    }

    x += cv_text(x, y, xmax - x, glyph_watch(),
                 dead ? dim : theme_style(ROLE_WATCHED)) + 1;
    x += cv_text(x, y, xmax - x, wt->comm[0] ? wt->comm : "?",
                 dead ? dim : theme_style(ROLE_VALUE)) + 1;
    x += cv_text(x, y, xmax - x, pid, dead ? dim : theme_style(ROLE_LABEL)) + 1;
    if (with_spark) {
        char val[24];
        int vw, sw;

        value_text(wt, WATCH_CPU, val, sizeof val);
        vw = cv_text_width(val);
        sw = xmax - x - 1 - VALUE_W;
        if (!dead && sw >= 4) {
            sparkline(x, y, sw, wt, WATCH_CPU,
                      theme_style(metric_role(wt, WATCH_CPU)));
            cv_text(xmax - vw, y, vw, val, theme_style(ROLE_VALUE));
        } else {
            cv_text(x, y, xmax - x, state,
                    dead ? dim : theme_style(ROLE_STATE_RUN));
        }
    } else {
        int sw = cv_text_width(state);

        cv_text(sw < xmax - x ? xmax - sw : x, y, xmax - x, state,
                dead ? dim : theme_style(ROLE_STATE_RUN));
    }
    if (selected && focused)
        cv_restyle((rect_t){ r.x, y, r.w, 1 }, theme_style(ROLE_SELECTION));
}

static void watch_draw(panel_t *p, const snapshot_t *s, rect_t r, int focused)
{
    int n = watch_count(), mpl, need, L, fit, sel, i, nmet;

    (void)s;
    p->blk_count = 0;
    if (r.w <= 0 || r.h <= 0)
        return;
    if (n == 0) {
        const char *msg = "press w on a process to watch it";
        int w = cv_text_width(msg);

        cv_text(r.x + (w < r.w ? (r.w - w) / 2 : 0), r.y + (r.h - 1) / 2,
                r.w, msg, theme_style(ROLE_DIM));
        return;
    }

    mpl = r.w >= WIDE_W ? 2 : 1;
    need = 1 + (WATCH_NMETRICS + mpl - 1) / mpl;
    L = r.h / n;
    if (L > need)
        L = need;
    if (L < 1)
        L = 1;
    nmet = (L - 1) * mpl;
    if (nmet > WATCH_NMETRICS)
        nmet = WATCH_NMETRICS;
    fit = r.h / L;
    if (fit > n)
        fit = n;

    sel = sel_entry(p);
    p->sel_pid = watch_get(sel)->pid;
    if (sel < p->scroll)
        p->scroll = sel;
    if (sel >= p->scroll + fit)
        p->scroll = sel - fit + 1;
    if (p->scroll > n - fit)
        p->scroll = n - fit;
    if (p->scroll < 0)
        p->scroll = 0;

    for (i = 0; i < fit; i++) {
        int e = p->scroll + i, y = r.y + i * L, m;
        const watch_t *wt = watch_get(e);
        int cw = (r.w - (mpl - 1) * 2) / mpl;

        header_line(r, y, wt, L == 1, e == sel, focused);
        for (m = 0; m < nmet; m++) {
            int line = 1 + m / mpl, col = m % mpl;

            metric(r.x + col * (cw + 2), y + line, cw, wt, m, !wt->alive);
        }
    }
    p->blk_first = p->scroll;
    p->blk_count = fit;
    p->blk_h = L;
    p->blk_y = r.y;
}

static void watch_info(panel_t *p, const snapshot_t *s, char *buf, size_t n)
{
    int i, dead = 0, cnt = watch_count();
    size_t len = 0;

    (void)p; (void)s;
    buf[0] = '\0';
    for (i = 0; i < cnt; i++)
        if (!watch_get(i)->alive)
            dead++;
    if (watch_name()[0])
        len += (size_t)snprintf(buf, n, "name: %s  ", watch_name());
    if (len >= n || cnt == 0)
        return;
    if (dead)
        snprintf(buf + len, n - len, "%d/%d  %d exited (Del)", cnt, WATCH_MAX,
                 dead);
    else
        snprintf(buf + len, n - len, "%d/%d", cnt, WATCH_MAX);
}

/* Select entry i here and its process in the list. */
static void select_entry(panel_t *p, const snapshot_t *s, int i)
{
    int n = watch_count();
    const watch_t *wt;

    if (n == 0)
        return;
    if (i < 0)
        i = 0;
    if (i >= n)
        i = n - 1;
    wt = watch_get(i);
    p->sel_pid = wt->pid;
    if (wt->alive && !ui_select_pid(s, wt->pid))
        ui_message("process %d is not in the list (filter or collapsed)",
                   wt->pid);
}

static int watch_key(panel_t *p, const snapshot_t *s, int key)
{
    int sel = sel_entry(p);

    switch (key) {
    case 'j': case KEY_DOWN:
        select_entry(p, s, sel + 1);
        return UI_REQ_NONE;
    case 'k': case KEY_UP:
        select_entry(p, s, sel - 1);
        return UI_REQ_NONE;
    case 'g': case KEY_HOME:
        select_entry(p, s, 0);
        return UI_REQ_NONE;
    case 'G': case KEY_END:
        select_entry(p, s, watch_count() - 1);
        return UI_REQ_NONE;
    case KEY_PGUP:
        select_entry(p, s, sel - (p->blk_count > 1 ? p->blk_count : 1));
        return UI_REQ_NONE;
    case KEY_PGDN:
        select_entry(p, s, sel + (p->blk_count > 1 ? p->blk_count : 1));
        return UI_REQ_NONE;
    case 'w':                           /* unwatch the selected block */
        if (sel >= 0) {
            const watch_t *wt = watch_get(sel);
            int pid = wt->pid;
            char comm[64];

            snprintf(comm, sizeof comm, "%s", wt->comm);
            watch_remove(pid);
            ui_message("stopped watching %d (%s)", pid, comm);
        }
        return UI_REQ_NONE;
    default:
        return -1;
    }
}

static int watch_mouse(panel_t *p, const snapshot_t *s, const term_mouse_t *m)
{
    int i;

    if (p->folded || p->blk_count == 0)
        return UI_REQ_NONE;
    if (m->button == MOUSE_WHEEL_UP || m->button == MOUSE_WHEEL_DOWN) {
        select_entry(p, s, sel_entry(p) + (m->button == MOUSE_WHEEL_UP ? -1 : 1));
        return UI_REQ_NONE;
    }
    if (m->button != MOUSE_LEFT || !m->press || m->y < p->blk_y)
        return UI_REQ_NONE;
    i = (m->y - p->blk_y) / p->blk_h;
    if (i < p->blk_count)
        select_entry(p, s, p->blk_first + i);
    return UI_REQ_NONE;
}

const panel_ops_t PANEL_WATCH = {
    "watch", "Watched", 1, 1, 20, 2,
    NULL, NULL, watch_draw, watch_info, watch_key, NULL, watch_mouse,
    NULL,
};
