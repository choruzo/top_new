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
/* frame buffer                                                        */
/* ------------------------------------------------------------------ */

static char g_frame[1 << 18];
static size_t g_framelen;
static int g_batch;
static int g_cols = 80, g_rows = 24;

static void fapp(const char *fmt, ...)
{
    va_list ap;
    int n;

    if (g_framelen + 1 >= sizeof g_frame)
        return;
    va_start(ap, fmt);
    n = vsnprintf(g_frame + g_framelen, sizeof g_frame - g_framelen, fmt, ap);
    va_end(ap);
    if (n > 0) {
        g_framelen += (size_t)n;
        if (g_framelen > sizeof g_frame - 1)
            g_framelen = sizeof g_frame - 1;
    }
}

static void put_line(const char *s, int highlight)
{
    size_t len = strlen(s), i;

    if (g_batch) {
        fapp("%s\n", s);
        return;
    }
    if ((int)len > g_cols)
        len = (size_t)g_cols;

    if (highlight)
        fapp("\x1b[7m");
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        fapp("%c", (c >= 32 && c < 127) ? (char)c : '?');
    }
    if (highlight) {
        int k;
        for (k = (int)len; k < g_cols; k++)
            fapp(" ");
        fapp("\x1b[0m");
    } else {
        fapp("\x1b[K");
    }
    fapp("\n");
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
}

void ui_set_size(int cols, int rows)
{
    g_cols = cols;
    g_rows = rows;
}

int ui_sort_key(void)
{
    return g_sort;
}

int ui_is_paused(void)
{
    return g_paused;
}

void ui_draw(const snapshot_t *s)
{
    char line[1024], tbuf[32], upbuf[64], a[16], b[16], c[16], t[40];
    struct tm tmv;
    time_t now = time(NULL);
    double buffcache;
    int nrows, i;

    ui_ensure_selection(s);

    g_framelen = 0;
    if (!g_batch)
        fapp("\x1b[H");

    localtime_r(&now, &tmv);
    strftime(tbuf, sizeof tbuf, "%H:%M:%S", &tmv);
    fmt_uptime(upbuf, sizeof upbuf, s->uptime);

    snprintf(line, sizeof line,
             "mtop - %s up %s,  load average: %.2f, %.2f, %.2f",
             tbuf, upbuf, s->load[0], s->load[1], s->load[2]);
    put_line(line, 0);

    snprintf(line, sizeof line,
             "Tasks: %zu total, %d running, %d sleeping, %d stopped, %d zombie",
             s->nprocs, s->nrun, s->nsleep, s->nstop, s->nzomb);
    put_line(line, 0);

    snprintf(line, sizeof line,
             "%%Cpu(s): %5.1f us, %5.1f sy, %5.1f ni, %5.1f id, "
             "%5.1f wa, %5.1f hi, %5.1f si, %5.1f st",
             s->cpu_pct[0], s->cpu_pct[2], s->cpu_pct[1], s->cpu_pct[3],
             s->cpu_pct[4], s->cpu_pct[5], s->cpu_pct[6], s->cpu_pct[7]);
    put_line(line, 0);

    buffcache = (double)(s->mem.buffers + s->mem.cached + s->mem.sreclaim) / 1024.0;
    snprintf(line, sizeof line,
             "MiB Mem : %10.1f total, %10.1f free, %10.1f used, %10.1f buff/cache",
             (double)s->mem.total / 1024.0,
             (double)s->mem.free_ / 1024.0,
             ((double)s->mem.total - (double)s->mem.avail) / 1024.0,
             buffcache);
    put_line(line, 0);

    snprintf(line, sizeof line,
             "MiB Swap: %10.1f total, %10.1f free, %10.1f used. %10.1f avail Mem",
             (double)s->mem.swap_total / 1024.0,
             (double)s->mem.swap_free / 1024.0,
             (double)(s->mem.swap_total - s->mem.swap_free) / 1024.0,
             (double)s->mem.avail / 1024.0);
    put_line(line, 0);

    put_line("", 0);

    snprintf(line, sizeof line,
             "%7s %-9s %3s %3s %8s %8s %8s %1s %5s %5s %9s %s",
             "PID", "USER", "PR", "NI", "VIRT", "RES", "SHR", "S",
             "%CPU", "%MEM", "TIME+", "COMMAND");
    put_line(line, 1);

    nrows = g_batch ? (int)s->nprocs : g_rows - 8;
    if (nrows < 0)
        nrows = 0;

    for (i = 0; i < (int)s->nprocs && i < nrows; i++) {
        const proc_t *p = &s->procs[i];

        fmt_mem(a, sizeof a, p->vsize);
        fmt_mem(b, sizeof b, p->rss);
        fmt_mem(c, sizeof c, p->shr);
        fmt_time_c(t, sizeof t, p->utime + p->stime);

        snprintf(line, sizeof line,
                 "%7d %-9.9s %3ld %3ld %8s %8s %8s %c %5.1f %5.1f %9s %s",
                 p->pid, user_of(p->uid), p->priority, p->nice,
                 a, b, c, p->state, p->pcpu, p->pmem, t, p->comm);
        put_line(line, p->pid == g_sel_pid && !g_batch);
    }

    if (g_batch) {
        fapp("\n");
        return;
    }

    /* pad so the status line always sits on the last row */
    for (i = (int)s->nprocs; i < nrows; i++)
        put_line("", 0);

    /* bottom status line */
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
        put_line(line, 1);
    }

    /* drop the trailing newline so the cursor does not scroll the screen */
    if (g_framelen > 0)
        g_framelen--;
}

void ui_render(void)
{
    fwrite(g_frame, 1, g_framelen, stdout);
    fflush(stdout);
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
    case 3:            /* Ctrl-C */
        term_request_quit();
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
