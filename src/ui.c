/*
 * ui.c - frame buffer, ANSI output, formatters, selection and key handling.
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

#include "term.h"
#include "util.h"

/* ------------------------------------------------------------------ */
/* frame buffer and clipped output                                     */
/* ------------------------------------------------------------------ */

static term_buf_t g_out;       /* one frame, reused; grows as needed */
static int g_batch;
static int g_cols = 80, g_rows = 24;
static int g_full = 1;         /* next frame clears the whole screen */

/* Columns taken by a code point. Not full wcwidth(): just the common
 * zero-width marks and the big East Asian wide / emoji blocks. */
static int cp_width(unsigned cp)
{
    static const unsigned zero[][2] = {
        { 0x0300, 0x036F }, { 0x200B, 0x200F }, { 0xFE00, 0xFE0F },
    };
    static const unsigned wide[][2] = {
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
static int utf8_decode(const unsigned char *s, unsigned *cp)
{
    unsigned c = s[0], v;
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

/* Length of an escape sequence at s (ESC [ params final, or ESC x), 0 if
 * it is not a complete one. */
static size_t esc_len(const unsigned char *s)
{
    size_t i = 1;

    if (s[1] == '[') {
        i = 2;
        while (s[i] >= 0x20 && s[i] <= 0x3F)
            i++;
        return (s[i] >= 0x40 && s[i] <= 0x7E) ? i + 1 : 0;
    }
    return (s[1] >= 0x20 && s[1] <= 0x7E) ? 2 : 0;
}

int ui_put_clipped(term_buf_t *b, const char *text, int cols)
{
    const unsigned char *s = (const unsigned char *)text;
    int used = 0, full = 0;

    while (*s) {
        const char *glyph = (const char *)s;
        size_t glen, adv = 1;
        int w = 1;

        /*
         * Escapes are copied even past the cut, so a trailing "\e[0m"
         * still resets the attributes.
         */
        if (*s == 0x1b && (glen = esc_len(s)) > 0) {
            term_buf_append(b, (const char *)s, glen);
            s += glen;
            continue;
        }
        glen = 1;
        if (*s < 0x20 || *s == 0x7F) {
            glyph = "?";
        } else if (*s >= 0x80) {
            unsigned cp = 0;
            int n = utf8_decode(s, &cp);

            if (n == 0) {                   /* invalid byte */
                glyph = "?";
            } else if (cp < 0xA0) {         /* C1 control, one '?' */
                glyph = "?";
                adv = (size_t)n;
            } else {
                glen = adv = (size_t)n;
                w = cp_width(cp);
            }
        }
        s += adv;
        if (full || used + w > cols) {
            full = 1;                       /* skip text, keep escapes */
            continue;
        }
        term_buf_append(b, glyph, glen);
        used += w;
    }
    return used;
}

static void put_spaces(int n)
{
    static const char sp[] = "                                ";

    while (n > 0) {
        int k = n < (int)sizeof sp - 1 ? n : (int)sizeof sp - 1;
        term_buf_append(&g_out, sp, (size_t)k);
        n -= k;
    }
}

/*
 * Copy text into dst replacing every control character with '?': C0 bytes,
 * DEL and the UTF-8 encoded C1 range (U+0080..U+009F, i.e. 0xC2 0x80..0x9F).
 * A process name is attacker-controlled (prctl/exec), so this is what keeps
 * it from injecting terminal sequences, on screen and in batch output alike.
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

/*
 * One row of plain text (no escapes of its own) inside rect r, sanitized
 * with sanitize_text(). In batch mode the row is printed whole, unclipped.
 */
static void put_row(ui_rect_t r, int row, const char *text, int highlight)
{
    char clean[1024];
    int used;

    sanitize_text(clean, sizeof clean, text);
    if (g_batch) {
        term_buf_puts(&g_out, clean);
        term_buf_append(&g_out, "\n", 1);
        return;
    }
    if (row < 0 || row >= r.h || r.w <= 0)
        return;

    term_buf_printf(&g_out, "\x1b[%d;%dH", r.y + row + 1, r.x + 1);
    if (highlight)
        term_buf_puts(&g_out, "\x1b[7m");
    used = ui_put_clipped(&g_out, clean, r.w);
    /*
     * \e[K only when the rect reaches the right edge and the text did not
     * fill it: with the cursor parked on the last column it would erase
     * the last character.
     */
    if (highlight || r.x + r.w < g_cols)
        put_spaces(r.w - used);
    else if (used < r.w)
        term_buf_puts(&g_out, "\x1b[K");
    if (highlight)
        term_buf_puts(&g_out, "\x1b[0m");
}

/* ------------------------------------------------------------------ */
/* formatters                                                          */
/* ------------------------------------------------------------------ */

static void fmt_mem(char *b, size_t n, unsigned long long bytes)
{
    double kb = (double)bytes / 1024.0;

    if (kb >= 1024.0 * 1024.0)
        snprintf(b, n, "%.1fg", kb / 1024.0 / 1024.0);
    else if (kb >= 1024.0)
        snprintf(b, n, "%.0fm", kb / 1024.0);
    else
        snprintf(b, n, "%.0fk", kb);
}

static void fmt_time_c(char *b, size_t n, unsigned long long ticks)
{
    unsigned long long hz = (unsigned long long)sysconst()->hz;
    unsigned long long cs = ticks * 100ULL / hz;
    unsigned long long sec = cs / 100ULL;
    unsigned long long m, h;

    cs %= 100ULL;
    m = sec / 60ULL;
    sec %= 60ULL;
    h = m / 60ULL;
    m %= 60ULL;

    if (h > 0)
        snprintf(b, n, "%llu:%02llu:%02llu", h, m, sec);
    else
        snprintf(b, n, "%llu:%02llu.%02llu", m, sec, cs);
}

static void fmt_uptime(char *b, size_t n, double up)
{
    long s = (long)up;
    long days = s / 86400, h = (s % 86400) / 3600, m = (s % 3600) / 60;

    if (days > 0)
        snprintf(b, n, "%ld day%s, %2ld:%02ld", days, days == 1 ? "" : "s", h, m);
    else
        snprintf(b, n, "%2ld:%02ld", h, m);
}

/* ------------------------------------------------------------------ */
/* status message / selection                                          */
/* ------------------------------------------------------------------ */

static int g_sel_pid = -1;
static int g_paused;
static int g_confirm;
static char g_msg[256];
static double g_msg_time = -100.0;
static int g_sort = 'P';   /* P cpu, M mem, T time, N pid */
static int g_scroll;       /* index of the first visible process row */

static void set_msg(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_msg, sizeof g_msg, fmt, ap);
    va_end(ap);
    g_msg_time = mono();
}

static int sel_index(const snapshot_t *s)
{
    size_t i;
    for (i = 0; i < s->nprocs; i++)
        if (s->procs[i].pid == g_sel_pid)
            return (int)i;
    return -1;
}

void ui_ensure_selection(const snapshot_t *s)
{
    if (s->nprocs == 0) {
        g_sel_pid = -1;
        return;
    }
    if (sel_index(s) < 0)
        g_sel_pid = s->procs[0].pid;
}

/* ------------------------------------------------------------------ */
/* drawing                                                             */
/* ------------------------------------------------------------------ */

void ui_init(int batch, int cols, int rows)
{
    g_batch = batch;
    g_cols = cols;
    g_rows = rows;
    g_full = 1;
}

void ui_set_size(int cols, int rows)
{
    if (cols != g_cols || rows != g_rows)
        g_full = 1;
    g_cols = cols;
    g_rows = rows;
}

void ui_invalidate(void)
{
    g_full = 1;
}

int ui_sort_key(void)
{
    return g_sort;
}

int ui_is_paused(void)
{
    return g_paused;
}

/* Rows of the process list inside a rect of height h (header 7, status 1). */
#define MAIN_FIXED_ROWS 8

/* Keep the selection visible, moving the scroll offset as little as possible. */
static void fix_scroll(const snapshot_t *s, int nrows)
{
    int idx = sel_index(s);
    int max_scroll = (int)s->nprocs > nrows ? (int)s->nprocs - nrows : 0;

    if (idx >= 0 && nrows > 0) {
        if (idx < g_scroll)
            g_scroll = idx;
        if (idx >= g_scroll + nrows)
            g_scroll = idx - nrows + 1;
    }
    if (g_scroll > max_scroll)
        g_scroll = max_scroll;
    if (g_scroll < 0)
        g_scroll = 0;
}

/*
 * The only "panel" for now: header, process list and status line, drawn
 * inside r. In batch mode r.h is ignored and every process is printed.
 */
static void draw_main(const snapshot_t *s, ui_rect_t r)
{
    char line[1024], tbuf[32], upbuf[64], a[16], b[16], c[16], t[40];
    struct tm tmv;
    time_t now = time(NULL);
    double buffcache;
    int nrows, first, i, row = 0;

    localtime_r(&now, &tmv);
    strftime(tbuf, sizeof tbuf, "%H:%M:%S", &tmv);
    fmt_uptime(upbuf, sizeof upbuf, s->uptime);

    snprintf(line, sizeof line,
             "mtop - %s up %s,  load average: %.2f, %.2f, %.2f",
             tbuf, upbuf, s->load[0], s->load[1], s->load[2]);
    put_row(r, row++, line, 0);

    snprintf(line, sizeof line,
             "Tasks: %zu total, %d running, %d sleeping, %d stopped, %d zombie",
             s->nprocs, s->nrun, s->nsleep, s->nstop, s->nzomb);
    put_row(r, row++, line, 0);

    snprintf(line, sizeof line,
             "%%Cpu(s): %5.1f us, %5.1f sy, %5.1f ni, %5.1f id, "
             "%5.1f wa, %5.1f hi, %5.1f si, %5.1f st",
             s->cpu_pct[0], s->cpu_pct[2], s->cpu_pct[1], s->cpu_pct[3],
             s->cpu_pct[4], s->cpu_pct[5], s->cpu_pct[6], s->cpu_pct[7]);
    put_row(r, row++, line, 0);

    buffcache = (double)(s->mem.buffers + s->mem.cached + s->mem.sreclaim) / 1024.0;
    snprintf(line, sizeof line,
             "MiB Mem : %10.1f total, %10.1f free, %10.1f used, %10.1f buff/cache",
             (double)s->mem.total / 1024.0,
             (double)s->mem.free_ / 1024.0,
             ((double)s->mem.total - (double)s->mem.avail) / 1024.0,
             buffcache);
    put_row(r, row++, line, 0);

    snprintf(line, sizeof line,
             "MiB Swap: %10.1f total, %10.1f free, %10.1f used. %10.1f avail Mem",
             (double)s->mem.swap_total / 1024.0,
             (double)s->mem.swap_free / 1024.0,
             (double)(s->mem.swap_total - s->mem.swap_free) / 1024.0,
             (double)s->mem.avail / 1024.0);
    put_row(r, row++, line, 0);

    put_row(r, row++, "", 0);

    snprintf(line, sizeof line,
             "%7s %-9s %3s %3s %8s %8s %8s %1s %5s %5s %9s %s",
             "PID", "USER", "PR", "NI", "VIRT", "RES", "SHR", "S",
             "%CPU", "%MEM", "TIME+", "COMMAND");
    put_row(r, row++, line, 1);

    if (g_batch) {
        nrows = (int)s->nprocs;
        first = 0;
    } else {
        nrows = r.h - MAIN_FIXED_ROWS;
        if (nrows < 0)
            nrows = 0;
        fix_scroll(s, nrows);
        first = g_scroll;
    }

    for (i = 0; i < nrows; i++) {
        const proc_t *p;
        int k = first + i;

        if (k >= (int)s->nprocs) {
            put_row(r, row++, "", 0);   /* blank the rest of the list */
            continue;
        }
        p = &s->procs[k];
        fmt_mem(a, sizeof a, p->vsize);
        fmt_mem(b, sizeof b, p->rss);
        fmt_mem(c, sizeof c, p->shr);
        fmt_time_c(t, sizeof t, p->utime + p->stime);

        snprintf(line, sizeof line,
                 "%7d %-9.9s %3ld %3ld %8s %8s %8s %c %5.1f %5.1f %9s %s",
                 p->pid, user_of(p->uid), p->priority, p->nice,
                 a, b, c, p->state, p->pcpu, p->pmem, t, p->comm);
        put_row(r, row++, line, p->pid == g_sel_pid && !g_batch);
    }

    if (g_batch)
        return;

    /* bottom status line, always on the last row of the rect */
    {
        const char *sortname = "cpu";
        if (g_sort == 'M') sortname = "mem";
        else if (g_sort == 'T') sortname = "time";
        else if (g_sort == 'N') sortname = "pid";

        if (g_confirm) {
            snprintf(line, sizeof line,
                     " Send SIGTERM to %d (%s)? [y/N]",
                     g_sel_pid, sel_index(s) >= 0 ? s->procs[sel_index(s)].comm : "?");
        } else if (g_msg[0] && mono() - g_msg_time < 4.0) {
            snprintf(line, sizeof line, " %s", g_msg);
        } else if (g_paused) {
            snprintf(line, sizeof line,
                     " PAUSED | space resume | sort:%s | q quit", sortname);
        } else {
            snprintf(line, sizeof line,
                     " sort:%s | q:quit P/M/T/N:sort j/k:move x:kill "
                     "space:pause +/-:delay",
                     sortname);
        }
        put_row(r, r.h - 1, line, 1);
    }
}

/* Below the minimum: one centered message instead of a clipped mess. */
static void draw_too_small(ui_rect_t r)
{
    char msg[64];
    int len, x;

    snprintf(msg, sizeof msg, "terminal too small (%dx%d)", r.w, r.h);
    len = (int)strlen(msg);
    if (len > r.w) {
        snprintf(msg, sizeof msg, "%dx%d", r.w, r.h);
        len = (int)strlen(msg);
    }
    x = len < r.w ? (r.w - len) / 2 : 0;
    term_buf_printf(&g_out, "\x1b[%d;%dH", r.y + r.h / 2 + 1, r.x + x + 1);
    ui_put_clipped(&g_out, msg, r.w - x);
}

void ui_draw(const snapshot_t *s)
{
    ui_rect_t screen = { 0, 0, g_cols, g_rows };
    int small = g_cols < UI_MIN_COLS || g_rows < UI_MIN_ROWS;

    ui_ensure_selection(s);
    term_buf_reset(&g_out);

    if (g_batch) {
        draw_main(s, screen);
        term_buf_append(&g_out, "\n", 1);
        return;
    }

    /*
     * Normal frames overwrite every row in place (\e[K clears the tail), so
     * the screen is only wiped after a resize or a resume (ui_set_size()
     * and ui_invalidate() set g_full). That also covers entering and
     * leaving the too-small state, which only a resize can do.
     */
    if (g_full)
        term_buf_puts(&g_out, "\x1b[H\x1b[2J");
    g_full = 0;

    if (small)
        draw_too_small(screen);
    else
        draw_main(s, screen);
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

static void move_selection(const snapshot_t *s, int delta)
{
    int idx = sel_index(s);

    if (idx < 0)
        return;
    idx += delta;
    if (idx < 0)
        idx = 0;
    if (idx >= (int)s->nprocs)
        idx = (int)s->nprocs - 1;
    g_sel_pid = s->procs[idx].pid;
}

int ui_handle_key(const snapshot_t *s, int key, double *delay)
{
    int req = UI_REQ_NONE;

    if (g_confirm) {
        int pid = g_sel_pid;
        int idx = sel_index(s);
        unsigned long long st = idx >= 0 ? s->procs[idx].starttime : 0;

        g_confirm = 0;
        if (key == 'y' || key == 'Y') {
            if (pid <= 0) {
                set_msg("nothing selected");
            } else if (st == 0 || proc_starttime(pid) != st) {
                set_msg("process %d is gone or was replaced, cancelled", pid);
            } else if (kill(pid, SIGTERM) == 0) {
                set_msg("SIGTERM sent to %d", pid);
            } else {
                set_msg("kill(%d) failed: %s", pid, strerror(errno));
            }
        } else {
            set_msg("kill cancelled");
        }
        return req;
    }

    switch (key) {
    case 'q':
    case 'Q':
    case 3:            /* Ctrl-C (ISIG is off in raw mode) */
        term_request_quit();
        break;
    case 26:           /* Ctrl-Z: suspend like a cooked-mode program */
        term_request_suspend();
        break;
    case 'P': case 'M': case 'T': case 'N':
        g_sort = key;
        req |= UI_REQ_RESORT;
        break;
    case 'j': case KEY_DOWN:
        move_selection(s, 1);
        break;
    case 'k': case KEY_UP:
        move_selection(s, -1);
        break;
    case KEY_PGDN:
        move_selection(s, 10);
        break;
    case KEY_PGUP:
        move_selection(s, -10);
        break;
    case 'g': case KEY_HOME:
        if (s->nprocs)
            g_sel_pid = s->procs[0].pid;
        break;
    case 'G': case KEY_END:
        if (s->nprocs)
            g_sel_pid = s->procs[s->nprocs - 1].pid;
        break;
    case ' ':
        g_paused = !g_paused;
        set_msg(g_paused ? "paused" : "resumed");
        break;
    case 'x':
        if (g_sel_pid > 0)
            g_confirm = 1;
        break;
    case 'r':
        set_msg("refreshed");
        req |= UI_REQ_REFRESH;
        break;
    case '+': case '=':
        *delay += 0.5;
        if (*delay > 30.0)
            *delay = 30.0;
        set_msg("delay %.1fs", *delay);
        break;
    case '-': case '_':
        *delay -= 0.5;
        if (*delay < 0.5)
            *delay = 0.5;
        set_msg("delay %.1fs", *delay);
        break;
    default:
        break;
    }

    return req;
}
