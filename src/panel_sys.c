/*
 * panel_sys.c - system panels: header (load, uptime, tasks), cpu (per-core
 * bars), mem (RAM and swap bars) and topmem (biggest processes by RSS).
 */
#define _GNU_SOURCE

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "format.h"
#include "glyphs.h"
#include "panel.h"
#include "theme.h"
#include "ui.h"

/* Label + value pair at *x, if it fits before xmax. Returns 0 if not. */
static int put_item(int *x, int y, int xmax, const char *label,
                    const char *value, int vrole)
{
    int lw = label[0] ? cv_text_width(label) + 1 : 0;
    int need = lw + cv_text_width(value);

    if (*x + need > xmax)
        return 0;
    if (lw)
        cv_text(*x, y, lw, label, theme_style(ROLE_LABEL));
    cv_text(*x + lw, y, need - lw, value, theme_style(vrole));
    *x += need + 2;
    return 1;
}

static double mem_used_kb(const meminfo_t *m)
{
    if (m->avail > 0 && m->avail <= m->total)
        return (double)(m->total - m->avail);
    /* no MemAvailable (old kernel): free + buffers + cache */
    {
        double used = (double)m->total - (double)m->free_ - (double)m->buffers
                    - (double)m->cached - (double)m->sreclaim;
        return used > 0.0 ? used : 0.0;
    }
}

/* ------------------------------------------------------------------ */
/* header                                                              */
/* ------------------------------------------------------------------ */

/*
 * Tasks: processes and threads, never mixed. In thread mode the snapshot
 * has one entry per thread (tgid = owner process); otherwise the thread
 * count is the sum of each process's nthreads. "running" counts what the
 * list shows (threads in thread mode). Higher levels are shorter, for
 * narrow screens: 1 drops the unreadable count, 2 "running", 3 threads.
 */
static void tasks_text(const snapshot_t *s, int level, char *buf, size_t n)
{
    size_t i, nproc = 0;
    unsigned long long nthr = 0;
    int len;

    if (ui_threads_mode()) {
        for (i = 0; i < s->nprocs; i++)
            if (s->procs[i].tgid <= 0 || s->procs[i].tgid == s->procs[i].pid)
                nproc++;
        nthr = s->nprocs;
    } else {
        nproc = s->nprocs;
        for (i = 0; i < s->nprocs; i++)
            nthr += s->procs[i].nthreads > 0 ? (unsigned)s->procs[i].nthreads
                                              : 1u;
    }
    if (level >= 3)
        len = snprintf(buf, n, "%zu", nproc);
    else if (level == 2)
        len = snprintf(buf, n, "%zu, %llu thr", nproc, nthr);
    else
        len = snprintf(buf, n, "%zu, %llu thr; %d running", nproc, nthr,
                       s->nrun);
    if (level == 0 && len > 0 && (size_t)len < n && s->ndenied > 0)
        snprintf(buf + len, n - (size_t)len, "; %d unreadable", s->ndenied);
}

static void header_draw(panel_t *p, const snapshot_t *s, rect_t r, int focused)
{
    /* longest first: the note qualifies the task count, so it goes right
     * after it and wins over memory and swap */
    static const char *const hidepid_notes[] = {
        "(/proc hidepid: only your processes are visible)",
        "(hidepid: only your processes)", "(hidepid)",
    };
    char buf[96], a[24], b[24];
    struct tm tmv;
    time_t now = time(NULL);
    int x = r.x, xmax = r.x + r.w, y = r.y;
    int ok = 1, hidepid = (s->restricted & SNAP_RESTRICT_HIDEPID) != 0;
    int nostat = (s->restricted & SNAP_RESTRICT_NOSTAT) != 0;

    (void)p; (void)focused;
    localtime_r(&now, &tmv);
    strftime(a, sizeof a, "%H:%M:%S", &tmv);

    /* keep room for at least the short hidepid note */
    if (hidepid)
        xmax -= cv_text_width(hidepid_notes[2]) + 2;
    ok = put_item(&x, y, xmax, "", "mtop", ROLE_TITLE);
    if (ok) ok = put_item(&x, y, xmax, "", a, ROLE_VALUE);
    if (ok && nostat &&
        !put_item(&x, y, xmax, "", "(system stats unavailable)", ROLE_DIM))
        ok = put_item(&x, y, xmax, "", "(no stats)", ROLE_DIM);
    fmt_uptime_short(b, sizeof b, s->uptime);
    if (ok && !nostat) ok = put_item(&x, y, xmax, "up", b, ROLE_VALUE);
    snprintf(buf, sizeof buf, "%.2f %.2f %.2f", s->load[0], s->load[1], s->load[2]);
    if (ok && !nostat) ok = put_item(&x, y, xmax, "load", buf, ROLE_VALUE);
    if (ok) {
        int level;

        for (ok = 0, level = 0; !ok && level <= 3; level++) {
            tasks_text(s, level, buf, sizeof buf);
            ok = put_item(&x, y, xmax, "tasks", buf, ROLE_VALUE);
        }
    }
    xmax = r.x + r.w;
    if (hidepid) {
        size_t i;
        int fit = 0;

        for (i = 0; !fit && i < 3; i++)
            fit = put_item(&x, y, xmax, "", hidepid_notes[i], ROLE_DIM);
        ok = ok && fit;
    }
    if (ok && s->nzomb > 0) {
        snprintf(buf, sizeof buf, "%d", s->nzomb);
        ok = put_item(&x, y, xmax, "zombie", buf, ROLE_STATE_BAD);
    }
    if (ok && s->mem.total > 0) {
        fmt_size(a, sizeof a, (unsigned long long)(mem_used_kb(&s->mem) * 1024.0));
        fmt_size(b, sizeof b, s->mem.total * 1024ULL);
        snprintf(buf, sizeof buf, "%s/%s", a, b);
        ok = put_item(&x, y, xmax, "mem", buf, ROLE_VALUE);
    }
    if (ok && s->mem.swap_total > 0) {
        fmt_size(a, sizeof a, (s->mem.swap_total - s->mem.swap_free) * 1024ULL);
        fmt_size(b, sizeof b, s->mem.swap_total * 1024ULL);
        snprintf(buf, sizeof buf, "%s/%s", a, b);
        put_item(&x, y, xmax, "swap", buf, ROLE_VALUE);
    }
    if (r.h >= 2 && !nostat) {
        static const char *names[8] = { "us", "ni", "sy", "id", "wa", "hi",
                                        "si", "st" };
        int i;

        x = r.x;
        put_item(&x, y + 1, xmax, "", "cpu", ROLE_TITLE);
        for (i = 0; i < 8; i++) {
            snprintf(buf, sizeof buf, "%.1f", s->cpu_pct[i]);
            if (!put_item(&x, y + 1, xmax, names[i], buf, ROLE_VALUE))
                break;
        }
    }
}

const panel_ops_t PANEL_HEADER = {
    "header", "", 0, 0, 20, 1,
    NULL, NULL, header_draw, NULL, NULL, NULL, NULL, NULL,
};

/* ------------------------------------------------------------------ */
/* cpu                                                                 */
/* ------------------------------------------------------------------ */

#define CPU_GAP       2     /* between core columns           */
#define CPU_MIN_BAR   4
#define CPU_COMFY_BAR 10    /* bar width that feels roomy     */
#define CPU_MAX_COLS  4

static int digits(int n)
{
    int d = 1;
    while (n >= 10) {
        n /= 10;
        d++;
    }
    return d;
}

/* label width: core numbers, at least "avg" */
static int cpu_label_w(const snapshot_t *s)
{
    int d = s->ncores > 0 ? digits(s->ncores - 1) : 1;
    return d < 3 ? 3 : d;
}

/* cell = label + ' ' + bar + ' ' + "100%" */
static int cpu_cell_w(int lw, int bar)
{
    return lw + 1 + bar + 1 + 4;
}

static int cpu_cols_fit(int w, int lw, int bar)
{
    int n = (w + CPU_GAP) / (cpu_cell_w(lw, bar) + CPU_GAP);
    if (n > CPU_MAX_COLS)
        n = CPU_MAX_COLS;
    return n < 1 ? 1 : n;
}

static int cpu_pref_cols(const snapshot_t *s, int w)
{
    int c = cpu_cols_fit(w, cpu_label_w(s), CPU_COMFY_BAR);

    if (c > s->ncores)
        c = s->ncores > 0 ? s->ncores : 1;
    return c;
}

static int cpu_pref_h(panel_t *p, const snapshot_t *s, int w)
{
    int cols;

    (void)p;
    if (s->ncores <= 0)
        return 3;                   /* title, average, breakdown */
    cols = cpu_pref_cols(s, w);
    return 2 + (s->ncores + cols - 1) / cols;
}

static void cpu_line(int x, int y, int w, int lw, const char *label,
                     double pct)
{
    char num[8];
    style_t track = theme_style(ROLE_BAR_TRACK);
    int role = theme_level_role(pct);
    int bar = w - lw - 6;

    if (pct < 0.0) pct = 0.0;
    if (pct > 100.0) pct = 100.0;
    {
        char lab[16];
        snprintf(lab, sizeof lab, "%*s", lw, label);
        cv_text(x, y, lw, lab, theme_style(ROLE_LABEL));
    }
    if (bar > 0)
        cv_bar(x + lw + 1, y, bar, pct / 100.0, theme_style(role), 1, &track);
    snprintf(num, sizeof num, "%3.0f%%", pct);
    cv_text(x + w - 4, y, 4, num, theme_style(role));
}

static void cpu_draw(panel_t *p, const snapshot_t *s, rect_t r, int focused)
{
    int lw = cpu_label_w(s);
    double busy = 100.0 - s->cpu_pct[3] - s->cpu_pct[4];
    int rows_avail, cols, rows, need, i, cw;

    (void)focused;
    p->hidden = 0;
    if (r.h <= 0 || r.w <= 0)
        return;

    cpu_line(r.x, r.y, r.w, lw, "avg", busy);
    rows_avail = r.h - 1;
    if (rows_avail <= 0)
        return;

    if (s->ncores <= 0) {
        static const char *names[8] = { "us", "ni", "sy", "id", "wa", "hi",
                                        "si", "st" };
        char buf[16];
        int x = r.x + lw + 1;

        for (i = 0; i < 8; i++) {
            if (i == 3)
                continue;           /* idle is the empty part of the bar */
            snprintf(buf, sizeof buf, "%.1f", s->cpu_pct[i]);
            if (!put_item(&x, r.y + 1, r.x + r.w, names[i], buf, ROLE_VALUE))
                break;
        }
        return;
    }

    cols = cpu_pref_cols(s, r.w);
    need = (s->ncores + rows_avail - 1) / rows_avail;
    if (need > cols)
        cols = need;
    i = cpu_cols_fit(r.w, lw, CPU_MIN_BAR);
    if (cols > i)
        cols = i;
    rows = (s->ncores + cols - 1) / cols;
    cw = (r.w - (cols - 1) * CPU_GAP) / cols;

    for (i = 0; i < s->ncores; i++) {
        int col = i / rows, row = i % rows;
        char lab[12];

        if (row >= rows_avail) {
            p->hidden++;
            continue;
        }
        snprintf(lab, sizeof lab, "%d", s->cores[i].id);
        cpu_line(r.x + col * (cw + CPU_GAP), r.y + 1 + row, cw, lw, lab,
                 s->cores[i].busy);
    }
}

static void cpu_info(panel_t *p, const snapshot_t *s, char *buf, size_t n)
{
    if (s->ncores <= 0)
        snprintf(buf, n, "%d CPU%s", s->ncpu, s->ncpu == 1 ? "" : "s");
    else if (p->hidden)
        snprintf(buf, n, "%d cores, %d not shown", s->ncores, p->hidden);
    else
        snprintf(buf, n, "%d core%s", s->ncores, s->ncores == 1 ? "" : "s");
}

const panel_ops_t PANEL_CPU = {
    "cpu", "CPU", 1, 1, 16, 2,
    cpu_pref_h, NULL, cpu_draw, cpu_info, NULL, NULL, NULL, NULL,
};

/* ------------------------------------------------------------------ */
/* mem                                                                 */
/* ------------------------------------------------------------------ */

static void mem_row(int x, int y, int w, const char *label,
                    double used, double cache, double total, int used_role)
{
    char a[16], b[16], txt[40];
    style_t track = theme_style(ROLE_BAR_TRACK);
    style_t su = theme_style(used_role), sc = theme_style(ROLE_MEM_CACHE);
    int tw, bar;

    fmt_size(a, sizeof a, (unsigned long long)(used * 1024.0));
    fmt_size(b, sizeof b, (unsigned long long)(total * 1024.0));
    snprintf(txt, sizeof txt, "%s/%s", a, b);
    tw = cv_text_width(txt);

    cv_text(x, y, 4, label, theme_style(ROLE_LABEL));
    bar = w - 5 - tw - 1;
    if (bar < 3) {
        bar = w - 5;
        tw = 0;
    }
    if (bar > 0 && total > 0.0) {
        /* stacked: cache first (longer), then used on top of it; the
         * partial cell of "used" gets the cache colour as background */
        cv_bar(x + 5, y, bar, (used + cache) / total, sc, 0, &track);
        su.bg = cache > 0.0 ? sc.fg : track.bg;
        cv_bar(x + 5, y, bar, used / total, su, 0, NULL);
    } else if (bar > 0) {
        cv_bar(x + 5, y, bar, 0.0, su, 0, &track);
    }
    if (tw)
        cv_text(x + w - tw, y, tw, txt, theme_style(ROLE_VALUE));
}

static void mem_draw(panel_t *p, const snapshot_t *s, rect_t r, int focused)
{
    const meminfo_t *m = &s->mem;
    double used = mem_used_kb(m);
    double cache = (double)(m->buffers + m->cached + m->sreclaim);

    (void)p; (void)focused;
    if (used + cache > (double)m->total)
        cache = (double)m->total - used;
    if (cache < 0.0)
        cache = 0.0;
    if (r.h >= 1)
        mem_row(r.x, r.y, r.w, "RAM", used, cache, (double)m->total,
                ROLE_MEM_USED);
    if (r.h >= 2)
        mem_row(r.x, r.y + 1, r.w, "Swap",
                (double)(m->swap_total - m->swap_free), 0.0,
                (double)m->swap_total, ROLE_SWAP);
}

static void mem_info(panel_t *p, const snapshot_t *s, char *buf, size_t n)
{
    (void)p;
    if (s->mem.total > 0)
        snprintf(buf, n, "%.0f%% used",
                 100.0 * mem_used_kb(&s->mem) / (double)s->mem.total);
    else
        buf[0] = '\0';
}

const panel_ops_t PANEL_MEM = {
    "mem", "Memory", 1, 1, 20, 3,
    NULL, NULL, mem_draw, mem_info, NULL, NULL, NULL, NULL,
};

/* ------------------------------------------------------------------ */
/* topmem                                                              */
/* ------------------------------------------------------------------ */

#define TOPMEM_MAX 128

static void topmem_draw(panel_t *p, const snapshot_t *s, rect_t r, int focused)
{
    size_t top[TOPMEM_MAX];
    int n = 0, want = r.h, i, nw, tw;
    size_t k;
    unsigned long long maxrss;
    style_t track = theme_style(ROLE_BAR_TRACK);

    (void)p; (void)focused;
    if (want > TOPMEM_MAX)
        want = TOPMEM_MAX;
    if (want <= 0 || r.w <= 0)
        return;

    /* top-N by RSS with an insertion into a small fixed array */
    for (k = 0; k < s->nprocs; k++) {
        unsigned long long rss = s->procs[k].rss;

        /* in thread mode every thread repeats its process's RSS: count
         * each process once, through its main thread */
        if (s->procs[k].pid != s->procs[k].tgid)
            continue;
        int j;

        if (rss == 0)
            continue;
        if (n == want && rss <= s->procs[top[n - 1]].rss)
            continue;
        j = n < want ? n++ : n - 1;
        while (j > 0 && s->procs[top[j - 1]].rss < rss) {
            top[j] = top[j - 1];
            j--;
        }
        top[j] = k;
    }
    if (n == 0) {
        cv_text(r.x, r.y, r.w, "no data", theme_style(ROLE_DIM));
        return;
    }
    maxrss = s->procs[top[0]].rss;

    nw = r.w / 3;
    if (nw > 20) nw = 20;
    if (nw < 6) nw = 6;
    tw = r.w >= 40 ? 13 : 6;            /* "  1.2G 12.3%" or "  1.2G" */

    for (i = 0; i < n; i++) {
        const proc_t *q = &s->procs[top[i]];
        char sz[16], txt[32];
        int y = r.y + i, bar = r.w - nw - 1 - tw - 1;

        cv_text(r.x, y, nw, q->comm, theme_style(ROLE_DEFAULT));
        if (bar >= 3)
            cv_bar(r.x + nw + 1, y, bar,
                   maxrss ? (double)q->rss / (double)maxrss : 0.0,
                   theme_style(ROLE_MEM_USED), 0, &track);
        fmt_size(sz, sizeof sz, q->rss);
        if (tw == 13)
            snprintf(txt, sizeof txt, "%6s %5.1f%%", sz, q->pmem);
        else
            snprintf(txt, sizeof txt, "%6s", sz);
        cv_text(r.x + r.w - tw, y, tw, txt, theme_style(ROLE_VALUE));
    }
}

static void topmem_info(panel_t *p, const snapshot_t *s, char *buf, size_t n)
{
    char a[16], b[16];

    (void)p;
    if (s->mem.total == 0) {
        buf[0] = '\0';
        return;
    }
    fmt_size(a, sizeof a, (unsigned long long)(mem_used_kb(&s->mem) * 1024.0));
    fmt_size(b, sizeof b, s->mem.total * 1024ULL);
    snprintf(buf, n, "RAM %s/%s", a, b);
}

const panel_ops_t PANEL_TOPMEM = {
    "topmem", "Top memory", 1, 1, 16, 2,
    NULL, NULL, topmem_draw, topmem_info, NULL, NULL, NULL, NULL,
};
