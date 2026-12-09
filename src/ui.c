/*
 * ui.c - glue between the snapshot and the panels: configuration, focus,
 * status line, key dispatch, the batch text output and the frame buffer.
 */
#define _GNU_SOURCE

#include "ui.h"

#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "canvas.h"
#include "columns.h"
#include "format.h"
#include "glyphs.h"
#include "layout.h"
#include "panel.h"
#include "theme.h"
#include "util.h"

static term_buf_t g_out;       /* one frame, reused; grows as needed */
static int g_batch;
static int g_cols = 80, g_rows = 24;
static int g_full = 1;         /* next frame clears the whole screen */
static int g_focus = -1;       /* focused panel index                */
static const snapshot_t *g_last; /* last snapshot seen, for layout    */

static int g_paused;
static char g_msg[256];
static double g_msg_time = -100.0;
static double g_delay_shown = 2.0;

static struct {
    int active;
    int pid;
    unsigned long long starttime;
    char comm[64];
} g_confirm;

/* ------------------------------------------------------------------ */
/* services for panels                                                 */
/* ------------------------------------------------------------------ */

void ui_message(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(g_msg, sizeof g_msg, fmt, ap);
    va_end(ap);
    g_msg_time = mono();
}

void ui_ask_kill(int pid, unsigned long long starttime, const char *comm)
{
    if (pid <= 0)
        return;
    g_confirm.active = 1;
    g_confirm.pid = pid;
    g_confirm.starttime = starttime;
    snprintf(g_confirm.comm, sizeof g_confirm.comm, "%s", comm);
}

/* ------------------------------------------------------------------ */
/* setup                                                               */
/* ------------------------------------------------------------------ */

static int focusable(int i)
{
    panel_t *p = layout_panel(i);
    return p && p->ops->focusable;
}

int ui_configure(const config_t *cfg, int batch, char *err, size_t errcap)
{
    char e[256];
    int i;

    glyphs_init(cfg->ascii);
    theme_init(batch ? LEVEL_NONE : theme_detect(cfg->colors));

    if (columns_configure(cfg->columns, e, sizeof e) < 0) {
        snprintf(err, errcap, "columns: %s", e);
        return -1;
    }
    if (columns_set_sort(cfg->sort, cfg->sort_desc, e, sizeof e) < 0) {
        snprintf(err, errcap, "sort: %s", e);
        return -1;
    }
    if (layout_parse(cfg->layout, err, errcap) < 0)
        return -1;

    /* procs gets the focus at start, else the first focusable panel */
    g_focus = -1;
    for (i = 0; i < layout_npanels(); i++)
        if (layout_panel(i)->ops == &PANEL_PROCS) {
            g_focus = i;
            break;
        }
    for (i = 0; g_focus < 0 && i < layout_npanels(); i++)
        if (focusable(i))
            g_focus = i;
    g_delay_shown = cfg->delay;
    return 0;
}

void ui_init(int batch, int cols, int rows)
{
    g_batch = batch;
    g_cols = cols;
    g_rows = rows;
    g_full = 1;
    if (!batch)
        cv_resize(cols, rows);
}

void ui_free(void)
{
    cv_free();
    term_buf_free(&g_out);
}

void ui_set_size(int cols, int rows)
{
    if (cols != g_cols || rows != g_rows) {
        g_full = 1;
        cv_resize(cols, rows);
    }
    g_cols = cols;
    g_rows = rows;
}

void ui_invalidate(void)
{
    g_full = 1;
}

int ui_is_paused(void)
{
    return g_paused;
}

size_t ui_frame_bytes(void)
{
    return g_out.len;
}

unsigned ui_needs(void)
{
    unsigned need = 0;
    int i;

    if (g_batch)
        return columns_need_all();
    /* what is visible depends on the rectangles of the current size */
    if (g_last && g_cols >= UI_MIN_COLS && g_rows >= UI_MIN_ROWS)
        layout_compute((rect_t){ 0, 0, g_cols, g_rows - 1 }, g_last);
    for (i = 0; i < layout_npanels(); i++) {
        panel_t *p = layout_panel(i);
        if (p->ops->needs)
            need |= p->ops->needs(p);
    }
    return need;
}

void ui_resort(snapshot_t *s)
{
    int i;

    columns_apply_sort(s);
    for (i = 0; i < layout_npanels(); i++) {
        panel_t *p = layout_panel(i);
        if (p->ops->refreshed)
            p->ops->refreshed(p, s);
    }
}

void ui_snapshot_ready(snapshot_t *s)
{
    g_last = s;
    ui_resort(s);
}

/* ------------------------------------------------------------------ */
/* batch output                                                        */
/* ------------------------------------------------------------------ */

/*
 * Copy text into dst replacing every control character with '?': C0 bytes,
 * DEL and the UTF-8 encoded C1 range (U+0080..U+009F, i.e. 0xC2 0x80..0x9F).
 * A process name is attacker-controlled (prctl/exec), so this is what keeps
 * it from injecting terminal sequences into batch output. (The canvas does
 * the same for the interactive screen.)
 */
static void sanitize_text(char *dst, size_t cap, const char *text)
{
    size_t i = 0, o = 0;

    while (text[i] && o < cap - 1) {
        unsigned char c = (unsigned char)text[i];

        if (c == 0xC2 && (unsigned char)text[i + 1] >= 0x80 &&
            (unsigned char)text[i + 1] <= 0x9F) {
            dst[o++] = '?';
            i += 2;
            continue;
        }
        dst[o++] = (c < 0x20 || c == 0x7F) ? '?' : (char)c;
        i++;
    }
    dst[o] = '\0';
}

static void batch_line(const char *text)
{
    char clean[1024];

    sanitize_text(clean, sizeof clean, text);
    term_buf_puts(&g_out, clean);
    term_buf_append(&g_out, "\n", 1);
}

/* One table cell: right-aligned cells may overflow, left-aligned ones are
 * cut to their width, the flexible one is printed whole. */
static void batch_cell(char *line, size_t cap, size_t *len,
                       const column_t *c, const char *text, int first)
{
    int n;

    if (*len >= cap)
        return;
    if (c->width == 0)
        n = snprintf(line + *len, cap - *len, "%s%s", first ? "" : " ", text);
    else if (c->align == ALIGN_RIGHT)
        n = snprintf(line + *len, cap - *len, "%s%*s", first ? "" : " ",
                     c->width, text);
    else
        n = snprintf(line + *len, cap - *len, "%s%-*.*s", first ? "" : " ",
                     c->width, c->width, text);
    if (n > 0)
        *len += (size_t)n;
    if (*len >= cap)
        *len = cap - 1;
}

static void draw_batch(const snapshot_t *s)
{
    char line[1024], tbuf[32], upbuf[64];
    struct tm tmv;
    time_t now = time(NULL);
    double buffcache;
    size_t i, len;
    int k, nc = columns_count();

    localtime_r(&now, &tmv);
    strftime(tbuf, sizeof tbuf, "%H:%M:%S", &tmv);
    fmt_uptime(upbuf, sizeof upbuf, s->uptime);

    snprintf(line, sizeof line,
             "mtop - %s up %s,  load average: %.2f, %.2f, %.2f",
             tbuf, upbuf, s->load[0], s->load[1], s->load[2]);
    batch_line(line);
    snprintf(line, sizeof line,
             "Tasks: %zu total, %d running, %d sleeping, %d stopped, %d zombie",
             s->nprocs, s->nrun, s->nsleep, s->nstop, s->nzomb);
    batch_line(line);
    snprintf(line, sizeof line,
             "%%Cpu(s): %5.1f us, %5.1f sy, %5.1f ni, %5.1f id, "
             "%5.1f wa, %5.1f hi, %5.1f si, %5.1f st",
             s->cpu_pct[0], s->cpu_pct[2], s->cpu_pct[1], s->cpu_pct[3],
             s->cpu_pct[4], s->cpu_pct[5], s->cpu_pct[6], s->cpu_pct[7]);
    batch_line(line);
    buffcache = (double)(s->mem.buffers + s->mem.cached + s->mem.sreclaim) / 1024.0;
    snprintf(line, sizeof line,
             "MiB Mem : %10.1f total, %10.1f free, %10.1f used, %10.1f buff/cache",
             (double)s->mem.total / 1024.0,
             (double)s->mem.free_ / 1024.0,
             ((double)s->mem.total - (double)s->mem.avail) / 1024.0,
             buffcache);
    batch_line(line);
    snprintf(line, sizeof line,
             "MiB Swap: %10.1f total, %10.1f free, %10.1f used. %10.1f avail Mem",
             (double)s->mem.swap_total / 1024.0,
             (double)s->mem.swap_free / 1024.0,
             (double)(s->mem.swap_total - s->mem.swap_free) / 1024.0,
             (double)s->mem.avail / 1024.0);
    batch_line(line);
    batch_line("");

    len = 0;
    line[0] = '\0';
    for (k = 0; k < nc; k++)
        batch_cell(line, sizeof line, &len, columns_get(k),
                   columns_get(k)->title, k == 0);
    batch_line(line);

    for (i = 0; i < s->nprocs; i++) {
        len = 0;
        line[0] = '\0';
        for (k = 0; k < nc; k++) {
            char cell[128];

            column_cell(columns_get(k), &s->procs[i], cell, sizeof cell);
            batch_cell(line, sizeof line, &len, columns_get(k), cell, k == 0);
        }
        batch_line(line);
    }
    term_buf_append(&g_out, "\n", 1);
}

/* ------------------------------------------------------------------ */
/* interactive frame                                                   */
/* ------------------------------------------------------------------ */

/* Below the minimum: one centered message instead of a clipped mess. */
static void draw_too_small(void)
{
    char msg[64];
    int len, x;

    snprintf(msg, sizeof msg, "terminal too small (%dx%d)", g_cols, g_rows);
    len = (int)strlen(msg);
    if (len > g_cols) {
        snprintf(msg, sizeof msg, "%dx%d", g_cols, g_rows);
        len = (int)strlen(msg);
    }
    x = len < g_cols ? (g_cols - len) / 2 : 0;
    cv_text(x, g_rows / 2, g_cols - x, msg, theme_style(ROLE_DEFAULT));
}

/* "key label" pairs; stops when the next one does not fit. */
static int put_hints(int x, int y, int xmax, const char *const *h, int n)
{
    style_t ks = theme_style(ROLE_STATUS_KEY), ls = theme_style(ROLE_STATUS);
    int i;

    for (i = 0; i + 1 < n; i += 2) {
        int need = cv_text_width(h[i]) + 1 + cv_text_width(h[i + 1]);

        if (x + need > xmax)
            break;
        x += cv_text(x, y, need, h[i], ks);
        x++;
        x += cv_text(x, y, need, h[i + 1], ls);
        x += 2;
    }
    return x;
}

static void draw_status(void)
{
    int y = g_rows - 1, x = 1, right;
    style_t st = theme_style(ROLE_STATUS);
    char buf[300], side[40];
    panel_t *fp = layout_panel(g_focus);

    cv_fill((rect_t){ 0, y, g_cols, 1 }, ' ', st);

    if (g_paused)
        snprintf(side, sizeof side, "PAUSED ");
    else
        snprintf(side, sizeof side, "%.1fs ", g_delay_shown);
    right = g_cols - cv_text_width(side);

    if (g_confirm.active) {
        style_t a = theme_style(ROLE_ALERT);

        snprintf(buf, sizeof buf, " Send SIGTERM to %d (%s)? [y/N] ",
                 g_confirm.pid, g_confirm.comm);
        cv_fill((rect_t){ 0, y, g_cols, 1 }, ' ', a);
        cv_text(0, y, g_cols, buf, a);
        return;
    }
    if (g_msg[0] && mono() - g_msg_time < 4.0) {
        cv_text(x, y, right - x - 1, g_msg, st);
    } else {
        static const char *const procs[] = {
            "Tab", "focus", "P/M/T/N", "sort", "</>", "column", "I", "invert",
            "x", "kill", "space", "pause", "+/-", "delay", "q", "quit",
        };
        static const char *const other[] = {
            "Tab", "focus", "space", "pause", "+/-", "delay", "q", "quit",
        };

        if (fp && fp->ops == &PANEL_PROCS)
            put_hints(x, y, right - 1, procs, (int)(sizeof procs / sizeof procs[0]));
        else
            put_hints(x, y, right - 1, other, (int)(sizeof other / sizeof other[0]));
    }
    if (right > x)
        cv_text(right, y, g_cols - right, side,
                theme_style(g_paused ? ROLE_ALERT : ROLE_STATUS));
}

void ui_draw(const snapshot_t *s)
{
    size_t mark;
    int full;

    term_buf_reset(&g_out);
    if (g_batch) {
        draw_batch(s);
        return;
    }

    cv_clear();
    if (g_cols < UI_MIN_COLS || g_rows < UI_MIN_ROWS) {
        draw_too_small();
    } else {
        layout_compute((rect_t){ 0, 0, g_cols, g_rows - 1 }, s);
        layout_draw(s, g_focus);
        cv_junctions();
        draw_status();
    }

    /*
     * Synchronized update (DEC mode 2026): terminals that know it show the
     * frame at once, the rest ignore an unknown private mode.
     */
    term_buf_puts(&g_out, "\x1b[?2026h");
    full = g_full;
    if (full) {
        term_buf_puts(&g_out, "\x1b[0m\x1b[H\x1b[2J");
        cv_invalidate();
    }
    g_full = 0;
    mark = g_out.len;
    cv_render(&g_out);
    if (g_out.len == mark && !full) {
        g_out.len = 0;                  /* nothing changed: write nothing */
        return;
    }
    term_buf_puts(&g_out, "\x1b[?2026l");
}

int ui_render(void)
{
    if (g_out.len == 0)
        return 0;
    return term_write_all(STDOUT_FILENO, g_out.data, g_out.len);
}

/* ------------------------------------------------------------------ */
/* key handling                                                        */
/* ------------------------------------------------------------------ */

static void cycle_focus(int dir)
{
    int n = layout_npanels(), i, k;

    if (n == 0)
        return;
    for (k = 1; k <= n; k++) {
        i = (((g_focus < 0 ? 0 : g_focus) + dir * k) % n + n) % n;
        if (focusable(i) && !layout_panel(i)->folded) {
            g_focus = i;
            return;
        }
    }
}

int ui_handle_key(const snapshot_t *s, int key, double *delay)
{
    int req = UI_REQ_NONE;
    panel_t *fp;

    if (g_confirm.active) {
        int pid = g_confirm.pid;

        g_confirm.active = 0;
        if (key == 'y' || key == 'Y') {
            if (proc_signal_checked(pid, g_confirm.starttime, SIGTERM) == 0)
                ui_message("SIGTERM sent to %d", pid);
            else if (errno == ESRCH)
                ui_message("process %d is gone or was replaced, cancelled", pid);
            else
                ui_message("kill(%d) failed: %s", pid, strerror(errno));
        } else {
            ui_message("kill cancelled");
        }
        return req;
    }

    switch (key) {
    case 'q':
    case 'Q':
    case 3:            /* Ctrl-C (ISIG is off in raw mode) */
        term_request_quit();
        return req;
    case 26:           /* Ctrl-Z: suspend like a cooked-mode program */
        term_request_suspend();
        return req;
    case 12:           /* Ctrl-L: repaint everything */
        ui_invalidate();
        return req;
    case '\t':
        cycle_focus(1);
        return req;
    case KEY_BTAB:
        cycle_focus(-1);
        return req;
    case ' ':
        g_paused = !g_paused;
        ui_message(g_paused ? "paused" : "resumed");
        return req;
    case 'r':
        ui_message("refreshed");
        return UI_REQ_REFRESH;
    case '+': case '=':
        *delay += 0.5;
        if (*delay > 30.0)
            *delay = 30.0;
        g_delay_shown = *delay;
        ui_message("delay %.1fs", *delay);
        return req;
    case '-': case '_':
        *delay -= 0.5;
        if (*delay < 0.5)
            *delay = 0.5;
        g_delay_shown = *delay;
        ui_message("delay %.1fs", *delay);
        return req;
    default:
        break;
    }

    fp = layout_panel(g_focus);
    if (fp && fp->ops->key) {
        int r = fp->ops->key(fp, s, key);
        if (r > 0)
            req |= r;
    }
    return req;
}
