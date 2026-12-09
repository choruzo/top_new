/*
 * panel_detail.c - everything about one process (phase 5): summary,
 * command line, paths, memory, I/O, open files, cgroup, threads and the
 * environment, read through procinfo.h for (pid, starttime) only while
 * the panel shows it.
 *
 * The content is a column of sections (two columns side by side when the
 * panel is wide) drawn through an "emitter" that counts virtual rows and
 * only puts on screen the ones inside the scrolled window, so scrolling
 * needs no line buffer. Every value that procinfo could not read shows
 * "-" or why ("permission denied"); when the process exits a banner says
 * so and the last data stays.
 *
 * One detail is open at a time (module state below); a layout with a
 * 'detail' panel shows it there, any other layout in the overlay panel
 * (layout.h). Keys while focused: scrolling, and the process actions on
 * the process shown (x F9 [ ] w f R, Space marks it).
 */
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "format.h"
#include "glyphs.h"
#include "marks.h"
#include "panel.h"
#include "procinfo.h"
#include "term.h"
#include "theme.h"
#include "ui.h"
#include "util.h"
#include "watch.h"

#define KEY_W       11          /* "Virt peak  "                         */
#define VAL_W       8           /* "1023.5M"                             */
#define BAR_W       12          /* inline bars, at most                  */
#define TWO_COL_W   100         /* two columns of sections from here     */
#define GAP_W       3           /* between the two columns               */
#define CMD_LINES   16          /* command line rows at most             */
#define PATH_LINES  4           /* exe / cwd rows at most                */
#define THR_MIN     5           /* thread rows even on a short panel     */
#define WHEEL_ROWS  3

/* ------------------------------------------------------------------ */
/* state                                                               */
/* ------------------------------------------------------------------ */

static struct {
    procinfo_t *pi;
    int tid;                    /* thread to highlight, 0 = none         */
    int env;                    /* environment expanded (e)              */
    int scroll, total, page;    /* content rows: first shown, all, shown */
    int *order;                 /* threads by %CPU, indices into pi      */
    int norder, order_cap;
    double pcpu;                /* -1 unknown                            */
    char parent[64];            /* parent's comm, "" unknown             */
} g_d = { NULL, 0, 0, 0, 0, 0, NULL, 0, 0, -1.0, "" };

static const pi_thread_t *g_sort_thr;   /* qsort context */

static int cmp_thr(const void *a, const void *b)
{
    const pi_thread_t *x = &g_sort_thr[*(const int *)a];
    const pi_thread_t *y = &g_sort_thr[*(const int *)b];

    if (x->pcpu != y->pcpu)
        return x->pcpu < y->pcpu ? 1 : -1;
    return (x->tid > y->tid) - (x->tid < y->tid);
}

/* What the snapshot adds (parent name, %CPU fallback) and the thread
 * order. Runs once per refresh, not per draw. */
static void sync(const snapshot_t *s)
{
    procinfo_t *pi = g_d.pi;
    const proc_t *q, *pp;
    int i, n;

    if (!pi)
        return;
    if (pi->alive) {
        q = s ? snap_find(s, pi->pid, pi->starttime, 0) : NULL;
        g_d.pcpu = pi->pcpu;
        /* the first refresh has no rate yet: the list's value then (in
         * thread mode the list has the leader thread only) */
        if (g_d.pcpu < 0.0 && q && !ui_threads_mode())
            g_d.pcpu = q->pcpu;
        pp = s && pi->ppid > 0 ? snap_find(s, pi->ppid, 0, 0) : NULL;
        if (pp)
            snprintf(g_d.parent, sizeof g_d.parent, "%s", pp->comm);
        else if (pi->ppid <= 0)
            g_d.parent[0] = '\0';
    }

    n = pi->threads ? pi->nthreads_read : 0;
    if (n > g_d.order_cap) {
        int cap = g_d.order_cap ? g_d.order_cap : 64;
        int *o;

        while (cap < n)
            cap *= 2;
        o = realloc(g_d.order, (size_t)cap * sizeof *o);
        if (!o) {
            n = g_d.order_cap;      /* show the ones that fit */
        } else {
            g_d.order = o;
            g_d.order_cap = cap;
        }
    }
    for (i = 0; i < n; i++)
        g_d.order[i] = i;
    g_sort_thr = pi->threads;
    if (n > 1)
        qsort(g_d.order, (size_t)n, sizeof g_d.order[0], cmp_thr);
    g_d.norder = n;
}

int detail_show(const snapshot_t *s, int pid, unsigned long long starttime,
                int tid)
{
    procinfo_t *pi;

    if (g_d.pi && g_d.pi->pid == pid && g_d.pi->starttime == starttime &&
        g_d.pi->alive) {
        g_d.tid = tid;
        return 0;
    }
    pi = procinfo_open(pid, starttime);
    if (!pi)
        return -1;
    if (!pi->alive) {
        procinfo_close(pi);
        return -2;
    }
    detail_hide();
    g_d.pi = pi;
    g_d.tid = tid;
    g_d.env = 0;
    g_d.scroll = 0;
    g_d.total = 0;
    g_d.pcpu = -1.0;
    g_d.parent[0] = '\0';
    sync(s);
    return 0;
}

void detail_refresh(const snapshot_t *s)
{
    if (!g_d.pi)
        return;
    if (g_d.pi->alive)
        procinfo_refresh(g_d.pi, mono());
    sync(s);
}

void detail_hide(void)
{
    procinfo_close(g_d.pi);
    g_d.pi = NULL;
    g_d.norder = 0;
    g_d.tid = 0;
}

int detail_pid(void)
{
    return g_d.pi ? g_d.pi->pid : -1;
}

unsigned long long detail_starttime(void)
{
    return g_d.pi ? g_d.pi->starttime : 0;
}

void detail_toggle_env(void)
{
    if (!g_d.pi) {
        ui_message("no process detail is open (Enter on a process)");
        return;
    }
    g_d.env = !g_d.env;
    if (g_d.env && g_d.pi->have_env == PI_DENIED)
        ui_message("the environment of another user's process is not readable");
}

/* ------------------------------------------------------------------ */
/* emitter: virtual rows, only the visible ones are drawn              */
/* ------------------------------------------------------------------ */

typedef struct {
    int x, w;                   /* column                                */
    int y0, h;                  /* the visible window on screen          */
    int scroll;
    int row;                    /* next virtual row                      */
} em_t;

/* Screen row of the next virtual row, or -1 when it is scrolled away. */
static int em_line(em_t *e)
{
    int y = e->row++ - e->scroll;

    return y >= 0 && y < e->h ? e->y0 + y : -1;
}

static const char *why(int have)
{
    return have == PI_DENIED ? "permission denied" : "-";
}

static int why_role(int have)
{
    return have == PI_DENIED ? ROLE_STATE_BAD : ROLE_DIM;
}

/* Text in at most w cells; cut with an ellipsis when it does not fit. */
static int put_clip(int x, int y, int w, const char *t, style_t st)
{
    if (w <= 0)
        return 0;
    if (cv_text_width(t) <= w)
        return cv_text(x, y, w, t, st);
    if (w == 1)
        return cv_text(x, y, 1, glyph_ellipsis(), st);
    cv_text(x, y, w - 1, t, st);
    cv_text(x + w - 1, y, 1, glyph_ellipsis(), st);
    return w;
}

/* "Memory ──────────" */
static void heading(em_t *e, const char *title, const char *hint)
{
    int y = em_line(e), x, k;
    style_t rule = theme_style(ROLE_BORDER);

    if (y < 0)
        return;
    x = e->x + cv_text(e->x, y, e->w, title, theme_style(ROLE_TITLE)) + 1;
    if (hint && x + cv_text_width(hint) + 2 <= e->x + e->w) {
        int hw = cv_text_width(hint);

        cv_text(e->x + e->w - hw, y, hw, hint, theme_style(ROLE_DIM));
        for (k = x; k < e->x + e->w - hw - 1; k++)
            cv_put(k, y, glyph_line(LINE_L | LINE_R), rule);
        return;
    }
    /* cv_put: plain rule cells, so no junctions with the panel borders */
    for (k = x; k < e->x + e->w; k++)
        cv_put(k, y, glyph_line(LINE_L | LINE_R), rule);
}

/* "Key        value  note"; the value keeps its room, the note is cut. */
static void kv2(em_t *e, const char *key, const char *val, int role,
                const char *note, int nrole)
{
    int y = em_line(e), x, xmax = e->x + e->w;

    if (y < 0)
        return;
    cv_text(e->x, y, KEY_W - 1, key, theme_style(ROLE_LABEL));
    x = e->x + KEY_W;
    if (x >= xmax)
        return;
    x += put_clip(x, y, xmax - x, val, theme_style(role));
    if (note && note[0] && x + 2 < xmax)
        put_clip(x + 2, y, xmax - x - 2, note, theme_style(nrole));
}

static void kv(em_t *e, const char *key, const char *val, int role)
{
    kv2(e, key, val, role, NULL, 0);
}

/* "RSS         512.0M [████▌      ] 3.1% of RAM": value right-aligned,
 * then a small bar when there is room. frac < 0: no bar. */
static void kv_bar(em_t *e, const char *key, const char *val, double frac,
                   int role, const char *note)
{
    int y = em_line(e), x, xmax = e->x + e->w, vw, bw;
    style_t track = theme_style(ROLE_BAR_TRACK);

    if (y < 0)
        return;
    cv_text(e->x, y, KEY_W - 1, key, theme_style(ROLE_LABEL));
    x = e->x + KEY_W;
    vw = cv_text_width(val);
    if (vw < VAL_W && x + VAL_W <= xmax)
        x += VAL_W - vw;
    x += put_clip(x, y, xmax - x, val, theme_style(ROLE_VALUE));
    if (frac < 0.0)
        return;
    if (frac > 1.0)
        frac = 1.0;
    bw = xmax - x - 1 - (note ? cv_text_width(note) + 1 : 0);
    if (bw > BAR_W)
        bw = BAR_W;
    if (bw >= 4) {
        cv_bar(x + 1, y, bw, frac, theme_style(role), 0, &track);
        x += 1 + bw;
    }
    if (note && x + 1 < xmax)
        put_clip(x + 1, y, xmax - x - 1, note, theme_style(ROLE_DIM));
}

/* Bytes of the first code point of t and its width in cells. */
static int cp_step(const char *t, int *cells)
{
    unsigned char c = (unsigned char)t[0];
    int len = c < 0x80 ? 1 : c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
    char tmp[8];
    int i;

    for (i = 1; i < len; i++)
        if (((unsigned char)t[i] & 0xC0) != 0x80) {
            len = i;                    /* broken sequence: cut it here */
            break;
        }
    if (c < 0x80) {
        *cells = 1;                     /* controls become '?' */
        return 1;
    }
    memcpy(tmp, t, (size_t)len);
    tmp[len] = '\0';
    *cells = cv_text_width(tmp);
    return len;
}

/*
 * Text wrapped over the value column, at a space when one falls in the
 * second half of the row; the first row shows key. At most maxl rows, the
 * last one ending in an ellipsis when text is left over. tail (if any)
 * follows the text in its own style, on the last row or on one more.
 * Returns the rows used.
 */
static int wrap(em_t *e, const char *key, const char *text, int role,
                int maxl, const char *tail, int trole)
{
    const char *t = text;
    int lines = 0, W = e->w - KEY_W, xs, y = -1, cells = 0;
    style_t st = theme_style(role);

    if (W < 4)
        return 0;
    xs = e->x + KEY_W;
    for (;;) {
        const char *p = t, *brk = NULL;
        char buf[1024];
        size_t len;
        int cut;

        cells = 0;
        while (*p) {
            int c, n = cp_step(p, &c);

            if (cells + c > W)
                break;
            cells += c;
            p += n;
            if (*p == ' ' && cells >= W / 2)
                brk = p + 1;
        }
        if (*p && brk)
            p = brk;
        if (p == t && *p) {             /* wider than the row: take one */
            int c;

            p += cp_step(p, &c);
        }
        cut = lines == maxl - 1 && *p;
        y = em_line(e);
        lines++;
        if (y >= 0) {
            if (lines == 1)
                cv_text(e->x, y, KEY_W - 1, key, theme_style(ROLE_LABEL));
            len = (size_t)(p - t) < sizeof buf - 1 ? (size_t)(p - t)
                                                    : sizeof buf - 1;
            memcpy(buf, t, len);
            buf[len] = '\0';
            cells = cv_text(xs, y, cut ? W - 1 : W, buf, st);
            if (cut)
                cv_text(xs + W - 1, y, 1, glyph_ellipsis(), st);
        }
        t = p;
        if (cut || !*t)
            break;
    }
    if (tail && !(*t)) {
        int tw = cv_text_width(tail);

        if (cells + tw <= W) {
            if (y >= 0)
                cv_text(xs + cells, y, tw, tail, theme_style(trole));
        } else {
            y = em_line(e);
            lines++;
            if (y >= 0)
                put_clip(xs, y, W, tail + (*tail == ' '), theme_style(trole));
        }
    }
    return lines;
}

/* ------------------------------------------------------------------ */
/* sections                                                            */
/* ------------------------------------------------------------------ */

static const char *state_name(char c)
{
    switch (c) {
    case 'R': return "running";
    case 'S': return "sleeping";
    case 'D': return "uninterruptible (disk)";
    case 'Z': return "zombie";
    case 'T': return "stopped";
    case 't': return "stopped (tracing)";
    case 'X': return "dead";
    case 'I': return "idle";
    case 'P': return "parked";
    case 'W': return "waking";
    default:  return "";
    }
}

static int state_role(char c)
{
    switch (c) {
    case 'R':           return ROLE_STATE_RUN;
    case 'D': case 'Z': return ROLE_STATE_BAD;
    case 'T': case 't': return ROLE_STATE_STOP;
    default:            return ROLE_VALUE;
    }
}

/* "45s", "12m 03s", "2h 03m", "3d 4h" */
static void fmt_age(char *b, size_t n, double secs)
{
    long s = secs > 0 ? (long)secs : 0;

    if (s < 60)
        snprintf(b, n, "%lds", s);
    else if (s < 3600)
        snprintf(b, n, "%ldm %02lds", s / 60, s % 60);
    else if (s < 86400)
        snprintf(b, n, "%ldh %02ldm", s / 3600, s % 3600 / 60);
    else
        snprintf(b, n, "%ldd %ldh", s / 86400, s % 86400 / 3600);
}

static void sec_summary(em_t *e, const snapshot_t *s, const procinfo_t *pi)
{
    char v[160], note[200], a[32], b[32];
    long hz = sysconst()->hz > 0 ? sysconst()->hz : 100;

    heading(e, "Summary", NULL);
    kv(e, "Name", pi->comm, ROLE_VALUE);
    snprintf(v, sizeof v, "%d", pi->pid);
    if (pi->ppid > 0 && g_d.parent[0])
        snprintf(note, sizeof note, "parent %d (%s)", pi->ppid, g_d.parent);
    else if (pi->ppid > 0)
        snprintf(note, sizeof note, "parent %d", pi->ppid);
    else
        snprintf(note, sizeof note, "no parent");
    kv2(e, "PID", v, ROLE_VALUE, note, ROLE_DIM);
    snprintf(v, sizeof v, "%c %s", pi->state ? pi->state : '?',
             state_name(pi->state));
    kv(e, "State", v, state_role(pi->state));
    snprintf(note, sizeof note, "uid %u/%u  gid %u/%u (real/effective)",
             (unsigned)pi->ruid, (unsigned)pi->euid, (unsigned)pi->rgid,
             (unsigned)pi->egid);
    if (pi->ruid != pi->euid)
        snprintf(v, sizeof v, "%s (as %s)", user_of(pi->ruid),
                 user_of(pi->euid));
    else
        snprintf(v, sizeof v, "%s", user_of(pi->euid));
    kv2(e, "User", v, ROLE_VALUE, note, ROLE_DIM);
    snprintf(v, sizeof v, "%ld", pi->priority);
    snprintf(note, sizeof note, "nice %ld", pi->nice);
    kv2(e, "Priority", v, ROLE_VALUE, note, ROLE_DIM);
    snprintf(v, sizeof v, "%d", pi->nthreads);
    kv(e, "Threads", v, ROLE_VALUE);

    {
        double since = (double)pi->starttime / (double)hz;
        time_t now = time(NULL), start;
        struct tm tm_s, tm_n;

        start = now - (time_t)(s->uptime - since);
        if (s->uptime <= 0.0 || pi->starttime == 0 ||
            !localtime_r(&start, &tm_s) || !localtime_r(&now, &tm_n)) {
            kv(e, "Started", "-", ROLE_DIM);
        } else {
            strftime(v, sizeof v, tm_s.tm_yday == tm_n.tm_yday &&
                     tm_s.tm_year == tm_n.tm_year ? "%H:%M:%S"
                                                  : "%b %d %H:%M", &tm_s);
            fmt_age(a, sizeof a, s->uptime - since);
            snprintf(note, sizeof note, "%s ago", a);
            kv2(e, "Started", v, ROLE_VALUE, note, ROLE_DIM);
        }
    }

    fmt_time_ticks(a, sizeof a, pi->utime);
    fmt_time_ticks(b, sizeof b, pi->stime);
    {
        char t[32];

        fmt_time_ticks(t, sizeof t, pi->utime + pi->stime);
        snprintf(note, sizeof note, "time %s (user %s, system %s)", t, a, b);
    }
    if (!pi->alive)
        snprintf(v, sizeof v, "-");
    else if (g_d.pcpu < 0.0)
        snprintf(v, sizeof v, "-");
    else
        snprintf(v, sizeof v, "%.1f%%", g_d.pcpu);
    kv2(e, "CPU", v, g_d.pcpu >= 0.0 && pi->alive
        ? theme_level_role(g_d.pcpu) : ROLE_DIM, note, ROLE_DIM);
    if (pi->vol_ctxt || pi->invol_ctxt) {
        snprintf(v, sizeof v, "%llu voluntary, %llu involuntary",
                 pi->vol_ctxt, pi->invol_ctxt);
        kv(e, "Switches", v, ROLE_VALUE);
    } else {
        kv(e, "Switches", "-", ROLE_DIM);
    }
}

static void sec_command(em_t *e, const procinfo_t *pi)
{
    heading(e, "Command", NULL);
    if (pi->have_cmdline != PI_YES)
        kv(e, "Line", why(pi->have_cmdline), why_role(pi->have_cmdline));
    else if (!pi->cmdline[0])
        kv2(e, "Line", "none", ROLE_DIM, "(kernel thread or zombie)",
            ROLE_DIM);
    else
        wrap(e, "Line", pi->cmdline, ROLE_DEFAULT, CMD_LINES, NULL, 0);
}

/* A path; " (deleted)" at the end is shown apart, as a warning. */
static void path_row(em_t *e, const char *key, int have, const char *path)
{
    static const char DEL[] = " (deleted)";
    char buf[PI_TEXT_MAX];
    size_t n, dl = sizeof DEL - 1;

    if (have != PI_YES) {
        kv(e, key, why(have), why_role(have));
        return;
    }
    n = strlen(path);
    if (n > dl && strcmp(path + n - dl, DEL) == 0) {
        memcpy(buf, path, n - dl);
        buf[n - dl] = '\0';
        wrap(e, key, buf, ROLE_VALUE, PATH_LINES, DEL, ROLE_STATE_BAD);
        return;
    }
    wrap(e, key, path[0] ? path : "-", path[0] ? ROLE_VALUE : ROLE_DIM,
         PATH_LINES, NULL, 0);
}

static void sec_paths(em_t *e, const procinfo_t *pi)
{
    heading(e, "Paths", NULL);
    path_row(e, "Exe", pi->have_exe, pi->exe);
    path_row(e, "Cwd", pi->have_cwd, pi->cwd);
}

static void sec_files(em_t *e, const procinfo_t *pi)
{
    char v[32];

    heading(e, "Files and cgroup", NULL);
    if (pi->have_fds == PI_YES) {
        snprintf(v, sizeof v, "%d", pi->nfds);
        kv(e, "Open FDs", v, ROLE_VALUE);
    } else {
        kv(e, "Open FDs", why(pi->have_fds), why_role(pi->have_fds));
    }
    if (pi->have_cgroup != PI_YES) {
        kv(e, "Cgroup", why(pi->have_cgroup), why_role(pi->have_cgroup));
    } else {
        /* v2: one path; v1: one "id:controllers:path" line each */
        const char *t = pi->cgroup;
        int first = 1;

        while (*t) {
            char line[PI_TEXT_MAX];
            const char *nl = strchr(t, '\n');
            size_t len = nl ? (size_t)(nl - t) : strlen(t);

            if (len >= sizeof line)
                len = sizeof line - 1;
            memcpy(line, t, len);
            line[len] = '\0';
            if (len)
                wrap(e, first ? "Cgroup" : "", line, ROLE_VALUE, PATH_LINES,
                     NULL, 0);
            first = first && !len;
            t += len + (nl ? 1 : 0);
            if (!nl)
                break;
        }
        if (first)
            kv(e, "Cgroup", "/", ROLE_VALUE);
    }
    if (pi->have_cgroup == PI_YES)
        kv(e, "Container", pi->container[0] ? pi->container : "none",
           pi->container[0] ? ROLE_VALUE : ROLE_DIM);
    else
        kv(e, "Container", "-", ROLE_DIM);
}

static void sec_memory(em_t *e, const snapshot_t *s, const procinfo_t *pi)
{
    char v[32], note[48];
    double ram = (double)s->mem.total * 1024.0;
    double swp = (double)s->mem.swap_total * 1024.0;
    double rss = (double)pi->rss;

    heading(e, "Memory", NULL);
    fmt_size(v, sizeof v, pi->rss);
    snprintf(note, sizeof note, "%.1f%% of RAM",
             ram > 0 ? 100.0 * rss / ram : 0.0);
    kv_bar(e, "RSS", v, ram > 0 ? rss / ram : -1.0, ROLE_MEM_USED, note);
    if (pi->vm_hwm) {
        fmt_size(v, sizeof v, pi->vm_hwm);
        kv_bar(e, "RSS peak", v, -1.0, 0, NULL);
    } else {
        kv(e, "RSS peak", "-", ROLE_DIM);
    }
    fmt_size(v, sizeof v, pi->vsize);
    kv_bar(e, "Virtual", v, -1.0, 0, NULL);
    if (pi->vm_peak) {
        fmt_size(v, sizeof v, pi->vm_peak);
        kv_bar(e, "Virt peak", v, -1.0, 0, NULL);
    } else {
        kv(e, "Virt peak", "-", ROLE_DIM);
    }
    if (pi->have_mem != PI_YES) {
        const char *w = why(pi->have_mem);
        int r = why_role(pi->have_mem);

        kv(e, "PSS", w, r);
        kv(e, "Swap", w, r);
        kv(e, "Anon/File", w, r);
        return;
    }
    fmt_size(v, sizeof v, pi->pss);
    kv_bar(e, "PSS", v, ram > 0 ? (double)pi->pss / ram : -1.0,
           ROLE_MEM_USED, "own share");
    fmt_size(v, sizeof v, pi->swap);
    kv_bar(e, "Swap", v, swp > 0 ? (double)pi->swap / swp : -1.0, ROLE_SWAP,
           swp > 0 ? "of swap" : "no swap");
    fmt_size(v, sizeof v, pi->anon);
    kv_bar(e, "Anon", v, rss > 0 ? (double)pi->anon / rss : -1.0,
           ROLE_MEM_USED, "of RSS");
    fmt_size(v, sizeof v, pi->file);
    kv_bar(e, "File", v, rss > 0 ? (double)pi->file / rss : -1.0,
           ROLE_MEM_CACHE, "of RSS");
    fmt_size(v, sizeof v, pi->shmem);
    kv_bar(e, "Shmem", v, rss > 0 ? (double)pi->shmem / rss : -1.0,
           ROLE_MEM_CACHE, "of RSS");
}

static void rate_text(char *b, size_t n, double rate)
{
    char t[24];

    if (rate < 0.0) {
        snprintf(b, n, "-/s");
        return;
    }
    fmt_size(t, sizeof t, (unsigned long long)rate);
    snprintf(b, n, "%s/s", t);
}

static void sec_io(em_t *e, const procinfo_t *pi)
{
    char v[64], note[64], a[24], b[24];

    heading(e, "I/O", NULL);
    if (pi->have_io != PI_YES) {
        kv(e, "Read", why(pi->have_io), why_role(pi->have_io));
        kv(e, "Write", why(pi->have_io), why_role(pi->have_io));
        return;
    }
    fmt_size(v, sizeof v, pi->read_bytes);
    rate_text(note, sizeof note, pi->read_rate);
    kv2(e, "Read", v, ROLE_VALUE, note, pi->read_rate > 0 ? ROLE_VALUE
                                                          : ROLE_DIM);
    fmt_size(v, sizeof v, pi->write_bytes);
    rate_text(note, sizeof note, pi->write_rate);
    kv2(e, "Write", v, ROLE_VALUE, note, pi->write_rate > 0 ? ROLE_VALUE
                                                            : ROLE_DIM);
    fmt_size(a, sizeof a, pi->rchar);
    fmt_size(b, sizeof b, pi->wchar);
    snprintf(v, sizeof v, "%s / %s", a, b);
    kv2(e, "Chars r/w", v, ROLE_VALUE, "incl. cache and pipes", ROLE_DIM);
    snprintf(v, sizeof v, "%llu / %llu", pi->syscr, pi->syscw);
    kv(e, "Syscalls", v, ROLE_VALUE);
}

/* Table of threads by %CPU: as many as the visible height allows. */
static void sec_threads(em_t *e, const procinfo_t *pi)
{
    int n = g_d.norder, i, shown, running = 0, y;
    char t[96];

    for (i = 0; i < n; i++)
        if (pi->threads[g_d.order[i]].state == 'R')
            running++;
    if (n > 0)
        snprintf(t, sizeof t, "%d, %d running", n, running);
    heading(e, "Threads", n > 0 ? t : NULL);
    if (n == 0) {
        kv(e, "Threads", "-", ROLE_DIM);
        return;
    }
    shown = e->h - 3;
    if (shown < THR_MIN)
        shown = THR_MIN;
    if (shown > n)
        shown = n;
    y = em_line(e);
    if (y >= 0) {
        snprintf(t, sizeof t, "%7s %s %5s %3s %s", "TID", "S", "%CPU", "CPU",
                 "NAME");
        cv_fill((rect_t){ e->x, y, e->w, 1 }, ' ', theme_style(ROLE_COL_HEADER));
        cv_text(e->x, y, e->w, t, theme_style(ROLE_COL_HEADER));
    }
    for (i = 0; i < shown; i++) {
        const pi_thread_t *th = &pi->threads[g_d.order[i]];
        char cpu[16];
        int x;

        y = em_line(e);
        if (y < 0)
            continue;
        if (th->pcpu < 0.0)
            snprintf(cpu, sizeof cpu, "-");
        else
            snprintf(cpu, sizeof cpu, "%.1f", th->pcpu);
        snprintf(t, sizeof t, "%7d ", th->tid);
        x = e->x + cv_text(e->x, y, e->w, t, theme_style(ROLE_VALUE));
        snprintf(t, sizeof t, "%c", th->state ? th->state : '?');
        x += cv_text(x, y, e->x + e->w - x, t, theme_style(state_role(th->state)));
        snprintf(t, sizeof t, " %5s %3d ", cpu, th->processor);
        x += cv_text(x, y, e->x + e->w - x, t, theme_style(th->pcpu > 0.0
                     ? theme_level_role(th->pcpu) : ROLE_DIM));
        put_clip(x, y, e->x + e->w - x, th->comm, theme_style(ROLE_DEFAULT));
        if (g_d.tid > 0 && th->tid == g_d.tid)
            cv_restyle((rect_t){ e->x, y, e->w, 1 },
                       theme_style(ROLE_SELECTION_DIM));
    }
    if (shown < n) {
        snprintf(t, sizeof t, "%d more (the busiest are shown)", n - shown);
        kv(e, "", t, ROLE_DIM);
    }
}

static void sec_env(em_t *e, const procinfo_t *pi)
{
    const char *t, *end;
    int count = 0;

    if (pi->have_env == PI_YES && pi->env)
        for (t = pi->env, end = pi->env + pi->env_len; t < end;
             t += strlen(t) + 1)
            if (*t)
                count++;
    heading(e, "Environment", g_d.env ? "e hides it" : "e shows it");
    if (pi->have_env == PI_DENIED) {
        kv(e, "", "not readable (another user)", ROLE_DIM);
        return;
    }
    if (pi->have_env != PI_YES || !pi->env) {
        kv(e, "", "-", ROLE_DIM);
        return;
    }
    if (!g_d.env) {
        char v[48];

        snprintf(v, sizeof v, "%d variable%s", count, count == 1 ? "" : "s");
        kv(e, "", v, ROLE_DIM);
        return;
    }
    for (t = pi->env, end = pi->env + pi->env_len; t < end;
         t += strlen(t) + 1) {
        const char *eq;
        char key[64];
        int y, x, xmax = e->x + e->w;
        size_t kl;

        if (!*t)
            continue;
        y = em_line(e);
        if (y < 0)
            continue;
        eq = strchr(t, '=');
        kl = eq ? (size_t)(eq - t) : strlen(t);
        if (kl >= sizeof key)
            kl = sizeof key - 1;
        memcpy(key, t, kl);
        key[kl] = '\0';
        x = e->x + put_clip(e->x, y, e->w / 2, key, theme_style(ROLE_LABEL));
        if (eq && x < xmax) {
            x += cv_text(x, y, 1, "=", theme_style(ROLE_DIM));
            put_clip(x, y, xmax - x, eq + 1, theme_style(ROLE_DEFAULT));
        }
    }
}

/* ------------------------------------------------------------------ */
/* panel                                                               */
/* ------------------------------------------------------------------ */

/* Every section through e (and e2, the right column, when two). Returns
 * the content height. */
static int layout_sections(const snapshot_t *s, rect_t r, int scroll,
                           int two)
{
    const procinfo_t *pi = g_d.pi;
    em_t a, b;

    a = (em_t){ r.x, r.w, r.y, r.h, scroll, 0 };
    if (two) {
        int lw = (r.w - GAP_W) / 2;

        a.w = lw;
        b = (em_t){ r.x + lw + GAP_W, r.w - lw - GAP_W, r.y, r.h, scroll, 0 };
        sec_summary(&a, s, pi);
        sec_command(&a, pi);
        sec_paths(&a, pi);
        sec_files(&a, pi);
        sec_memory(&b, s, pi);
        sec_io(&b, pi);
        sec_threads(&b, pi);
        if (b.row > a.row)
            a.row = b.row;
        a.w = r.w;
        sec_env(&a, pi);
        return a.row;
    }
    sec_summary(&a, s, pi);
    sec_command(&a, pi);
    sec_paths(&a, pi);
    sec_memory(&a, s, pi);
    sec_io(&a, pi);
    sec_files(&a, pi);
    sec_threads(&a, pi);
    sec_env(&a, pi);
    return a.row;
}

static void detail_draw(panel_t *p, const snapshot_t *s, rect_t r, int focused)
{
    const procinfo_t *pi = g_d.pi;
    int two, total, maxs;

    (void)p;
    (void)focused;
    if (r.w <= 0 || r.h <= 0)
        return;
    if (!pi) {
        const char *msg = "Enter on a process shows it here";
        int w = cv_text_width(msg);

        cv_text(r.x + (w < r.w ? (r.w - w) / 2 : 0), r.y + (r.h - 1) / 2,
                r.w, msg, theme_style(ROLE_DIM));
        return;
    }
    if (!pi->alive) {
        style_t a = theme_style(ROLE_ALERT);

        cv_fill((rect_t){ r.x, r.y, r.w, 1 }, ' ', a);
        put_clip(r.x + 1, r.y, r.w - 1,
                 "process exited; the last data read is shown", a);
        r.y++;
        r.h--;
        if (r.h <= 0)
            return;
    }
    /* one space on each side, the content does not touch the borders */
    if (r.w > 24) {
        r.x++;
        r.w -= 2;
    }
    two = r.w >= TWO_COL_W;
    g_d.page = r.h;
    total = layout_sections(s, r, g_d.scroll, two);
    maxs = total > r.h ? total - r.h : 0;
    if (g_d.scroll > maxs) {
        /* the content got shorter (or the panel taller): draw again at
         * the clamped offset */
        g_d.scroll = maxs;
        cv_fill(r, ' ', theme_style(ROLE_DEFAULT));
        total = layout_sections(s, r, g_d.scroll, two);
    }
    g_d.total = total;
}

static void detail_info(panel_t *p, const snapshot_t *s, char *buf, size_t n)
{
    (void)p; (void)s;
    buf[0] = '\0';
    if (!g_d.pi)
        return;
    if (g_d.total > g_d.page)
        snprintf(buf, n, "%d-%d/%d", g_d.scroll + 1,
                 g_d.scroll + g_d.page < g_d.total ? g_d.scroll + g_d.page
                                                   : g_d.total, g_d.total);
}

static const char *detail_title(panel_t *p)
{
    static char t[96];

    (void)p;
    if (!g_d.pi)
        return NULL;
    snprintf(t, sizeof t, "Detail %d %.40s%s", g_d.pi->pid, g_d.pi->comm,
             g_d.pi->alive ? "" : " (exited)");
    return t;
}

static void scroll_by(int delta)
{
    int maxs = g_d.total > g_d.page ? g_d.total - g_d.page : 0;

    g_d.scroll += delta;
    if (g_d.scroll > maxs)
        g_d.scroll = maxs;
    if (g_d.scroll < 0)
        g_d.scroll = 0;
}

static void toggle_watch(const proc_t *q)
{
    if (watch_contains(q->pid)) {
        watch_remove(q->pid);
        ui_message("stopped watching %d (%s)", q->pid, q->comm);
        return;
    }
    switch (watch_add(q->pid, q->starttime, q->comm)) {
    case 0:
        ui_message("watching %d (%s)", q->pid, q->comm);
        break;
    case 1:
        break;
    default:
        ui_message("the watch list is full (%d processes)", WATCH_MAX);
        break;
    }
}

/* The process actions, on the process shown and only on it. */
static int act(const snapshot_t *s, int key)
{
    const proc_t *q;
    int r = UI_REQ_NONE;

    if (!g_d.pi)
        return UI_REQ_NONE;
    q = g_d.pi->alive ? snap_find(s, g_d.pi->pid, g_d.pi->starttime, 0) : NULL;
    if (!q) {
        ui_message("process %d (%s) exited", g_d.pi->pid, g_d.pi->comm);
        return UI_REQ_NONE;
    }
    ui_act_single(1);
    switch (key) {
    case 'x':       ui_ask_kill(q); break;
    case KEY_F(9):  ui_signal_menu(q); break;
    case '[':       r = ui_renice(s, q, -1); break;
    case ']':       r = ui_renice(s, q, 1); break;
    case 'f':       ui_follow(q); break;
    case 'w':       toggle_watch(q); break;
    case 'R':       ui_rule_form(q); break;
    case ' ':
        if (marks_toggle(q->pid, q->starttime) < 0)
            ui_message("at most %d processes can be marked", MARKS_MAX);
        else
            ui_message(marks_has(q->pid, q->starttime) ? "%d (%s) marked"
                       : "%d (%s) unmarked", q->pid, q->comm);
        break;
    default:        break;
    }
    ui_act_single(0);
    return r;
}

static int detail_key(panel_t *p, const snapshot_t *s, int key)
{
    int page = g_d.page > 1 ? g_d.page - 1 : 1;

    (void)p;
    switch (key) {
    case 'j': case KEY_DOWN:    scroll_by(1); return UI_REQ_NONE;
    case 'k': case KEY_UP:      scroll_by(-1); return UI_REQ_NONE;
    case KEY_PGDN:              scroll_by(page); return UI_REQ_NONE;
    case KEY_PGUP:              scroll_by(-page); return UI_REQ_NONE;
    case 'g': case KEY_HOME:    g_d.scroll = 0; return UI_REQ_NONE;
    case 'G': case KEY_END:     g_d.scroll = 1 << 28; return UI_REQ_NONE;  /* the draw clamps it */
    case 'x': case KEY_F(9): case '[': case ']': case 'f': case 'w':
    case 'R': case ' ':
        return act(s, key);
    case KEY_LEFT: case KEY_RIGHT:
        return UI_REQ_NONE;             /* not the hidden list's tree */
    default:
        return -1;
    }
}

static int detail_mouse(panel_t *p, const snapshot_t *s, const term_mouse_t *m)
{
    (void)p; (void)s;
    if (m->button == MOUSE_WHEEL_UP)
        scroll_by(-WHEEL_ROWS);
    else if (m->button == MOUSE_WHEEL_DOWN)
        scroll_by(WHEEL_ROWS);
    return UI_REQ_NONE;
}

const panel_ops_t PANEL_DETAIL = {
    "detail", "Detail", 1, 1, 20, 3,
    NULL, NULL, detail_draw, detail_info, detail_key, NULL, detail_mouse,
    detail_title,
};
