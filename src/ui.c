/*
 * ui.c - glue between the snapshot and the panels: configuration, focus,
 * the bottom bar, the filter line, pop-up menus, the help window, key and
 * mouse dispatch, the batch text output and the frame buffer.
 *
 * Keys come from the table in keys.c: the dispatcher, the help window and
 * the bottom bar are all built from it.
 */
#define _GNU_SOURCE

#include "ui.h"

#include <errno.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "canvas.h"
#include "columns.h"
#include "format.h"
#include "glyphs.h"
#include "keys.h"
#include "layout.h"
#include "marks.h"
#include "panel.h"
#include "sigtab.h"
#include "theme.h"
#include "tree.h"
#include "util.h"
#include "view.h"
#include "watch.h"

#define MSG_SECONDS   4.0
#define JUMP_SECONDS  1.0       /* type-ahead in menus                    */
#define WHEEL_ROWS    3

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

/* A signal waiting for y/N: to one process, or to every mark (multi). */
static struct {
    int active;
    int sig;
    int multi;
    int pid;
    unsigned long long starttime;
    char comm[64];
} g_confirm;

static int g_tree;              /* tree view (t) */

/* followed process (f) */
static struct {
    int pid;                    /* -1 = none */
    unsigned long long starttime;
    char comm[64];
} g_follow = { -1, 0, "" };

/* target of the open signals menu (no marks: one process) */
static struct {
    int pid;
    unsigned long long starttime;
    char comm[64];
} g_sigtarget;

enum { MODE_LIST, MODE_FILTER, MODE_MENU, MODE_HELP };
static int g_mode;

/* the / line: UTF-8 bytes, cursor as a byte offset */
static char g_edit[VIEW_TEXT_MAX];
static int g_elen, g_ecur;

/* pop-up menus */
#define MENU_MAX 256
enum { MENU_USER, MENU_SORT, MENU_SIGNAL };

typedef struct {
    char label[64];
    long long value;            /* uid (-1 = all), column index or signal */
    int mark;                   /* current choice                 */
} menu_item_t;

static struct {
    int kind;
    const char *title;
    char title_buf[80];
    menu_item_t items[MENU_MAX];
    int n, sel, scroll;
    char jump[16];              /* type-ahead prefix */
    int jlen;
    double jtime;
    rect_t box;                 /* geometry of the last draw */
    int rows;
} g_menu;

/* help window */
static int g_help_scroll, g_help_rows, g_help_total;

/* bottom bar items of the last frame, for clicks */
typedef struct {
    int x0, x1;
    const keybind_t *b;
} hit_t;

#define MAX_HITS 24
static hit_t g_hits[MAX_HITS];
static int g_nhits;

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

int ui_tree_mode(void)
{
    return g_tree;
}

/* "SIGTERM", or "signal 34" for one the table does not name. */
static const char *sig_label(int sig, char *buf, size_t n)
{
    const char *name = sig_name(sig);

    if (name)
        snprintf(buf, n, "SIG%s", name);
    else
        snprintf(buf, n, "signal %d", sig);
    return buf;
}

static const char *err_text(int e)
{
    switch (e) {
    case EPERM: case EACCES: return "permission denied";
    case ESRCH:              return "process gone or replaced";
    case ENOSYS:             return "not available";
    default:                 return strerror(e);
    }
}

/* Send sig now: to every mark when there are marks, else to pid. */
static void send_signal(int sig, int pid, unsigned long long starttime,
                        const char *comm)
{
    char name[32];

    sig_label(sig, name, sizeof name);
    if (marks_count() > 0) {
        int i, n = marks_count(), ok = 0, err = 0;

        for (i = 0; i < n; i++) {
            const mark_t *m = marks_get(i);

            if (proc_signal_checked(m->pid, m->starttime, sig) == 0)
                ok++;
            else
                err = errno;
        }
        if (ok == n)
            ui_message("%s sent to %d marked process%s", name, n,
                       n == 1 ? "" : "es");
        else
            ui_message("%s sent to %d of %d marked processes (%s)", name, ok,
                       n, err_text(err));
        return;
    }
    if (proc_signal_checked(pid, starttime, sig) == 0)
        ui_message("%s sent to %d (%s)", name, pid, comm);
    else
        ui_message("%s to %d (%s) failed: %s", name, pid, comm,
                   err_text(errno));
}

static void ask_signal(int sig, const proc_t *q)
{
    if (marks_count() == 0 && !q)
        return;
    g_confirm.active = 1;
    g_confirm.sig = sig;
    g_confirm.multi = marks_count() > 0;
    g_confirm.pid = q ? q->pid : -1;
    g_confirm.starttime = q ? q->starttime : 0;
    snprintf(g_confirm.comm, sizeof g_confirm.comm, "%s", q ? q->comm : "");
}

void ui_ask_kill(const proc_t *q)
{
    ask_signal(SIGTERM, q);
}

int ui_renice(const snapshot_t *s, const proc_t *q, int delta)
{
    int n = marks_count(), i, ok = 0, fail = 0, err = 0;

    if (n == 0) {
        long nv;

        if (!q)
            return UI_REQ_NONE;
        nv = q->nice + delta;
        if (nv < -20 || nv > 19) {
            ui_message("%d (%s): nice is already %ld", q->pid, q->comm,
                       q->nice);
            return UI_REQ_NONE;
        }
        if (proc_renice_checked(q->pid, q->starttime, (int)nv) == 0) {
            ui_message("%d (%s): nice %ld -> %ld", q->pid, q->comm, q->nice,
                       nv);
            return UI_REQ_REFRESH;
        }
        err = errno;
        ui_message("renice %d (%s) failed: %s%s", q->pid, q->comm,
                   err_text(err),
                   delta < 0 && (err == EPERM || err == EACCES)
                       ? " (lowering nice needs root)" : "");
        return UI_REQ_NONE;
    }

    /* every mark one step from its own value; the snapshot is in column
     * order here, so this is a linear lookup (only on a key press) */
    for (i = 0; i < n; i++) {
        const mark_t *m = marks_get(i);
        const proc_t *p = snap_find(s, m->pid, m->starttime, 0);
        long nv;

        if (!p) {
            fail++;
            err = ESRCH;
            continue;
        }
        nv = p->nice + delta;
        if (nv < -20 || nv > 19)
            continue;                   /* already at the limit */
        if (proc_renice_checked(p->pid, p->starttime, (int)nv) == 0) {
            ok++;
        } else {
            fail++;
            err = errno;
        }
    }
    if (fail == 0)
        ui_message("nice %+d: %d of %d marked processes", delta, ok, n);
    else
        ui_message("nice %+d: %d of %d marked processes, %d failed: %s%s",
                   delta, ok, n, fail, err_text(err),
                   delta < 0 && (err == EPERM || err == EACCES)
                       ? " (lowering nice needs root)" : "");
    return ok ? UI_REQ_REFRESH : UI_REQ_NONE;
}

int ui_follow_pid(void)
{
    return g_follow.pid;
}

void ui_follow_release(const char *why)
{
    if (g_follow.pid <= 0)
        return;
    g_follow.pid = -1;
    if (why)
        ui_message("%s", why);
}

void ui_follow(const proc_t *q)
{
    if (g_follow.pid > 0 && (!q || q->pid == g_follow.pid)) {
        ui_follow_release("follow stopped");
        return;
    }
    if (!q)
        return;
    g_follow.pid = q->pid;
    g_follow.starttime = q->starttime;
    snprintf(g_follow.comm, sizeof g_follow.comm, "%s", q->comm);
    ui_message("following %d (%s); f again to stop", q->pid, q->comm);
}

int ui_select_pid(const snapshot_t *s, int pid)
{
    int i, found = 0;

    if (procs_row_of(s, pid) < 0)
        return 0;
    for (i = 0; i < layout_npanels(); i++) {
        panel_t *p = layout_panel(i);

        if (p->ops == &PANEL_PROCS) {
            p->sel_pid = pid;
            found = 1;
        }
    }
    if (found && g_follow.pid > 0 && pid != g_follow.pid)
        ui_follow_release("follow stopped (selection moved)");
    return found;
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

    g_tree = cfg->tree == CONFIG_ON;
    view_set_text("");
    view_set_cmdline(cfg->cmdline == CONFIG_ON);
    view_set_hide_kthreads(cfg->hide_kthreads == CONFIG_ON);
    view_set_user(0, 0);
    if (cfg->user[0]) {
        uid_t uid;

        if (user_lookup(cfg->user, &uid) < 0) {
            snprintf(err, errcap, "user: no such user '%s'", cfg->user);
            return -1;
        }
        view_set_user(1, uid);
    }
    term_set_mouse(!batch && term_mouse_wanted(cfg->mouse));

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
    tree_free();
    view_free();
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

double ui_redraw_due(void)
{
    double due = g_msg_time + MSG_SECONDS;

    if (!g_msg[0] || due < mono() - 0.5)
        return 0.0;
    return due;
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
    layout_auto_watch(watch_count() > 0);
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

/* The view changed (filter, user, kthreads, tree): rebuild it (and the
 * tree order over it) and let the panels fix their selections. */
static void refilter(const snapshot_t *s)
{
    int i;

    view_build(s);
    if (g_tree)
        tree_build(s);
    for (i = 0; i < layout_npanels(); i++) {
        panel_t *p = layout_panel(i);
        if (p->ops->refreshed)
            p->ops->refreshed(p, s);
    }
}

static void menu_users(const snapshot_t *s);

void ui_resort(snapshot_t *s)
{
    columns_apply_sort(s);
    refilter(s);
    if (g_mode == MODE_MENU && g_menu.kind == MENU_USER)
        menu_users(s);
}

/*
 * Bookkeeping of a fresh snapshot, while it is still in the collector's
 * pid order: drop marks of processes that are gone, release a follow whose
 * process died, and show "watched process exited" events.
 */
static void housekeeping(const snapshot_t *s)
{
    char ev[200], last[200];
    int nev = 0, sorted = 1;

    if (marks_count() > 0 || g_follow.pid > 0)
        sorted = snap_pid_sorted(s);
    marks_prune(s);
    if (g_follow.pid > 0 &&
        !snap_find(s, g_follow.pid, g_follow.starttime, sorted)) {
        char why[128];

        snprintf(why, sizeof why, "followed process %d (%s) exited",
                 g_follow.pid, g_follow.comm);
        ui_follow_release(why);
    }
    while (watch_take_event(ev, sizeof ev)) {
        memcpy(last, ev, sizeof last);
        nev++;
    }
    if (nev == 1)
        ui_message("%s", last);
    else if (nev > 1)
        ui_message("%d watched processes exited; last: %s", nev, last);
}

void ui_snapshot_ready(snapshot_t *s)
{
    g_last = s;
    housekeeping(s);
    ui_resort(s);
}

void ui_set_tree(const snapshot_t *s, int on)
{
    g_tree = on != 0;
    if (s)
        refilter(s);
}

void ui_set_filter(const snapshot_t *s, const char *text, int cmdline)
{
    view_set_text(text);
    view_set_cmdline(cmdline);
    if (s)
        refilter(s);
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

#define BATCH_LINE 4096         /* command lines can be long */

static void batch_line(const char *text)
{
    char clean[BATCH_LINE];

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
    char line[BATCH_LINE], tbuf[32], upbuf[64];
    struct tm tmv;
    time_t now = time(NULL);
    double buffcache;
    size_t i, len, nv;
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

    /* the view applies config_t.user, cmdline and hide_kthreads; in tree
     * mode the rows follow the tree and the command gets its prefix */
    nv = procs_rows();
    for (i = 0; i < nv; i++) {
        const proc_t *p = procs_row(s, i);

        if (!p)
            break;
        len = 0;
        line[0] = '\0';
        for (k = 0; k < nc; k++) {
            const column_t *c = columns_get(k);
            char cell[BATCH_LINE];

            if (g_tree && strcmp(c->id, "command") == 0) {
                char pre[TREE_DEPTH_MAX * 9 + 8];
                size_t pl;

                procs_tree_prefix(i, 0, pre, sizeof pre);
                pl = strlen(pre);
                memcpy(cell, pre, pl + 1);
                column_cell(c, p, cell + pl, sizeof cell - pl);
            } else {
                column_cell(c, p, cell, sizeof cell);
            }
            batch_cell(line, sizeof line, &len, c, cell, k == 0);
        }
        batch_line(line);
    }
    term_buf_append(&g_out, "\n", 1);
}

/* ------------------------------------------------------------------ */
/* drawing helpers                                                     */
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

/* A bordered box with a title; the inside is cleared. */
static void draw_box(rect_t r, const char *title)
{
    style_t bs = theme_style(ROLE_BORDER_FOCUS);
    int i;

    cv_fill(r, ' ', theme_style(ROLE_DEFAULT));
    for (i = 1; i < r.w - 1; i++) {
        cv_put(r.x + i, r.y, glyph_line(LINE_L | LINE_R), bs);
        cv_put(r.x + i, r.y + r.h - 1, glyph_line(LINE_L | LINE_R), bs);
    }
    for (i = 1; i < r.h - 1; i++) {
        cv_put(r.x, r.y + i, glyph_line(LINE_U | LINE_D), bs);
        cv_put(r.x + r.w - 1, r.y + i, glyph_line(LINE_U | LINE_D), bs);
    }
    cv_put(r.x, r.y, glyph_line(LINE_D | LINE_R), bs);
    cv_put(r.x + r.w - 1, r.y, glyph_line(LINE_D | LINE_L), bs);
    cv_put(r.x, r.y + r.h - 1, glyph_line(LINE_U | LINE_R), bs);
    cv_put(r.x + r.w - 1, r.y + r.h - 1, glyph_line(LINE_U | LINE_L), bs);
    if (title && r.w > 6) {
        char t[64];

        snprintf(t, sizeof t, " %s ", title);
        cv_text(r.x + 2, r.y, r.w - 4, t, theme_style(ROLE_TITLE_FOCUS));
    }
}

/* Width of a bar item: "key label" plus two spaces after it. */
static int hint_w(const keybind_t *b)
{
    return cv_text_width(b->bar) + 1 + cv_text_width(b->hint) + 2;
}

/*
 * The bottom-bar items of ctx that fit in w cells: the highest priority
 * level whose items (all of that level and better) fit, so narrow screens
 * drop the least important ones first. Returns the level (0 = nothing).
 */
static int hints_level(int ctx, int w, int *used)
{
    size_t n, i;
    const keybind_t *t = keys_table(&n);
    int level, best = 0;

    *used = 0;
    for (level = 1; level <= 16; level++) {
        int total = 0;

        for (i = 0; i < n; i++)
            if (t[i].ctx == ctx && t[i].bar && t[i].prio <= level)
                total += hint_w(&t[i]);
        if (total > w)
            break;
        best = level;
        *used = total;
    }
    return best;
}

/* Draw the items of ctx at x (up to xmax) and remember them for clicks. */
static void put_hints(int ctx, int x, int y, int xmax)
{
    style_t ks = theme_style(ROLE_STATUS_KEY), ls = theme_style(ROLE_STATUS);
    size_t n, i;
    const keybind_t *t = keys_table(&n);
    int used, level = hints_level(ctx, xmax - x, &used);

    for (i = 0; i < n; i++) {
        const keybind_t *b = &t[i];
        int x0 = x;

        if (b->ctx != ctx || !b->bar || b->prio > level)
            continue;
        x += cv_text(x, y, xmax - x, b->bar, ks);
        x++;
        x += cv_text(x, y, xmax - x, b->hint, ls);
        if (g_nhits < MAX_HITS)
            g_hits[g_nhits++] = (hit_t){ x0, x, b };
        x += 2;
    }
}

/* Display width of the first n bytes of s. */
static int width_n(const char *s, int n)
{
    char tmp[VIEW_TEXT_MAX];

    if (n > (int)sizeof tmp - 1)
        n = (int)sizeof tmp - 1;
    memcpy(tmp, s, (size_t)n);
    tmp[n] = '\0';
    return cv_text_width(tmp);
}

/* The / line: label, the text scrolled so the cursor shows, a block
 * cursor, and the editing hints on the right. */
static void draw_filter_line(int y, int right)
{
    style_t st = theme_style(ROLE_STATUS), ks = theme_style(ROLE_STATUS_KEY);
    style_t cur = theme_style(ROLE_SELECTION);
    int x = 1, used, start = 0, fw, cx;

    x += cv_text(x, y, right - x, "Filter:", ks);
    x++;
    /* hints get what is left after a reasonable input field */
    hints_level(KCTX_FILTER, right - x - 24, &used);
    fw = right - x - used - 1;
    if (fw < 4)
        fw = right - x - 1;
    if (fw < 2)
        return;
    put_hints(KCTX_FILTER, x + fw + 1, y, right);

    /* scroll the text so the cursor cell fits */
    while (start < g_ecur && width_n(g_edit + start, g_ecur - start) > fw - 1) {
        start++;
        while (start < g_ecur && (g_edit[start] & 0xC0) == 0x80)
            start++;
    }
    cv_text(x, y, fw, g_edit + start, st);
    cx = x + width_n(g_edit + start, g_ecur - start);
    if (cx < x + fw) {
        char under[8] = " ";

        if (g_ecur < g_elen) {
            int k = 1;

            while (g_ecur + k < g_elen && (g_edit[g_ecur + k] & 0xC0) == 0x80)
                k++;
            memcpy(under, g_edit + g_ecur, (size_t)k);
            under[k] = '\0';
        }
        cv_text(cx, y, 2, under, cur);
    }
}

static void draw_status(void)
{
    int y = g_rows - 1, x = 1, right;
    style_t st = theme_style(ROLE_STATUS);
    char buf[300], side[40];

    g_nhits = 0;
    cv_fill((rect_t){ 0, y, g_cols, 1 }, ' ', st);

    if (g_paused)
        snprintf(side, sizeof side, "PAUSED ");
    else
        snprintf(side, sizeof side, "%.1fs ", g_delay_shown);
    right = g_cols - cv_text_width(side);

    if (g_confirm.active) {
        style_t a = theme_style(ROLE_ALERT);

        char name[32];

        sig_label(g_confirm.sig, name, sizeof name);
        if (g_confirm.multi)
            snprintf(buf, sizeof buf, " Send %s to %d marked process%s? [y/N] ",
                     name, marks_count(), marks_count() == 1 ? "" : "es");
        else
            snprintf(buf, sizeof buf, " Send %s to %d (%s)? [y/N] ",
                     name, g_confirm.pid, g_confirm.comm);
        cv_fill((rect_t){ 0, y, g_cols, 1 }, ' ', a);
        cv_text(0, y, g_cols, buf, a);
        return;
    }
    if (g_mode == MODE_FILTER)
        draw_filter_line(y, right - 1);
    else if (g_mode == MODE_LIST && g_msg[0] && mono() - g_msg_time < MSG_SECONDS)
        cv_text(x, y, right - x - 1, g_msg, st);
    else
        put_hints(g_mode == MODE_MENU ? KCTX_MENU
                  : g_mode == MODE_HELP ? KCTX_HELP : KCTX_LIST,
                  x, y, right - 1);
    if (right > x)
        cv_text(right, y, g_cols - right, side,
                theme_style(g_paused ? ROLE_ALERT : ROLE_STATUS));
}

/* ------------------------------------------------------------------ */
/* menus                                                               */
/* ------------------------------------------------------------------ */

static int cmp_uid_name(const void *a, const void *b)
{
    uid_t x = *(const uid_t *)a, y = *(const uid_t *)b;
    int r = strcmp(user_of(x), user_of(y));

    return r ? r : (x > y) - (x < y);
}

static void menu_add(const char *label, long long value, int mark)
{
    menu_item_t *it;

    if (g_menu.n >= MENU_MAX)
        return;
    it = &g_menu.items[g_menu.n++];
    snprintf(it->label, sizeof it->label, "%s", label);
    it->value = value;
    it->mark = mark;
}

/* "All users" and every user with a process in the frame, by name. Keeps
 * the highlighted user when rebuilt on a new frame. */
static void menu_users(const snapshot_t *s)
{
    static uid_t uids[MENU_MAX];
    long long keep;
    uid_t cur = 0;
    int has = view_user(&cur), nu = 0, i, found = 0;
    size_t k;

    if (g_mode == MODE_MENU && g_menu.n > 0)
        keep = g_menu.items[g_menu.sel].value;
    else
        keep = has ? (long long)cur : -1;

    for (k = 0; s && k < s->nprocs; k++) {
        uid_t u = s->procs[k].uid;

        for (i = 0; i < nu && uids[i] != u; i++)
            ;
        if (i == nu && nu < MENU_MAX - 2)
            uids[nu++] = u;
        if (has && u == cur)
            found = 1;
    }
    if (has && !found)
        uids[nu++] = cur;               /* filtered user with no process */
    qsort(uids, (size_t)nu, sizeof uids[0], cmp_uid_name);

    g_menu.n = 0;
    g_menu.sel = 0;
    menu_add("All users", -1, !has);
    for (i = 0; i < nu; i++) {
        menu_add(user_of(uids[i]), (long long)uids[i], has && uids[i] == cur);
        if ((long long)uids[i] == keep)
            g_menu.sel = g_menu.n - 1;
    }
}

static void menu_sort(void)
{
    const column_t *sc = columns_sort_col();
    int k;

    g_menu.n = 0;
    g_menu.sel = 0;
    for (k = 0; k < columns_count(); k++) {
        const column_t *c = columns_get(k);
        char label[48];

        snprintf(label, sizeof label, "%-8s %s", c->title, c->id);
        menu_add(label, k, c == sc);
        if (c == sc)
            g_menu.sel = k;
    }
}

static void menu_signals(void)
{
    size_t n, i;
    const sig_entry_t *t = sig_table(&n);

    g_menu.n = 0;
    g_menu.sel = 0;
    for (i = 0; i < n; i++) {
        char label[64];

        snprintf(label, sizeof label, "%-2d %-6s %s", t[i].sig, t[i].name,
                 t[i].desc);
        menu_add(label, t[i].sig, 0);
    }
}

void ui_signal_menu(const proc_t *q)
{
    int nm = marks_count();

    if (nm == 0 && !q)
        return;
    g_sigtarget.pid = q ? q->pid : -1;
    g_sigtarget.starttime = q ? q->starttime : 0;
    snprintf(g_sigtarget.comm, sizeof g_sigtarget.comm, "%s", q ? q->comm : "");
    if (nm > 0)
        snprintf(g_menu.title_buf, sizeof g_menu.title_buf,
                 "Signal to %d marked", nm);
    else
        snprintf(g_menu.title_buf, sizeof g_menu.title_buf,
                 "Signal to %d %.40s", q->pid, q->comm);
    g_menu.kind = MENU_SIGNAL;
    g_menu.title = g_menu.title_buf;
    g_menu.scroll = 0;
    g_menu.jlen = 0;
    menu_signals();
    g_mode = MODE_MENU;
}

static void open_menu(const snapshot_t *s, int kind)
{
    g_menu.kind = kind;
    g_menu.scroll = 0;
    g_menu.jlen = 0;
    g_menu.n = 0;
    if (kind == MENU_USER) {
        g_menu.title = "Show user";
        g_mode = MODE_LIST;             /* menu_users: not a rebuild */
        menu_users(s);
    } else {
        g_menu.title = "Sort by";
        menu_sort();
    }
    g_mode = MODE_MENU;
}

static int menu_accept(const snapshot_t *s)
{
    const menu_item_t *it = &g_menu.items[g_menu.sel];

    g_mode = MODE_LIST;
    if (g_menu.n == 0)
        return UI_REQ_NONE;
    if (g_menu.kind == MENU_SIGNAL) {
        int sig = (int)it->value;

        if (marks_count() > 0) {
            ask_signal(sig, NULL);      /* several processes: ask first */
        } else if (g_sigtarget.pid > 0) {
            send_signal(sig, g_sigtarget.pid, g_sigtarget.starttime,
                        g_sigtarget.comm);
            return UI_REQ_REFRESH;
        }
        return UI_REQ_NONE;
    }
    if (g_menu.kind == MENU_USER) {
        if (it->value < 0) {
            view_set_user(0, 0);
            ui_message("showing all users");
        } else {
            view_set_user(1, (uid_t)it->value);
            ui_message("user: %s", it->label);
        }
        refilter(s);
        return UI_REQ_NONE;
    }
    {
        const column_t *c = columns_get((int)it->value);

        if (c == columns_sort_col())
            columns_sort_toggle();
        else
            columns_sort_by_id(c->id);
        ui_message("sort: %s %s", columns_sort_col()->title,
                   columns_sort_desc() ? "descending" : "ascending");
        return UI_REQ_RESORT;
    }
}

static void menu_move(int delta)
{
    g_menu.sel += delta;
    if (g_menu.sel >= g_menu.n)
        g_menu.sel = g_menu.n - 1;
    if (g_menu.sel < 0)
        g_menu.sel = 0;
}

static int ieq_prefix(const char *s, const char *p, int n)
{
    int i;

    for (i = 0; i < n; i++) {
        char a = s[i], b = p[i];

        if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
        if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
        if (a != b)
            return 0;
    }
    return 1;
}

/*
 * j and k move like the arrows unless a type-ahead is in progress (a key
 * typed less than JUMP_SECONDS ago); other printable keys jump to the
 * first item whose label starts with what was typed.
 */
static int menu_key(const snapshot_t *s, int key)
{
    double now = mono();
    int jumping = g_menu.jlen > 0 && now - g_menu.jtime < JUMP_SECONDS;
    const keybind_t *b;
    int page = g_menu.rows > 1 ? g_menu.rows - 1 : 1;

    if (!jumping)
        g_menu.jlen = 0;
    if (key > 0x20 && key < 0x7F && (jumping || (key != 'j' && key != 'k'))) {
        int i;

        if (g_menu.jlen < (int)sizeof g_menu.jump - 1)
            g_menu.jump[g_menu.jlen++] = (char)key;
        g_menu.jtime = now;
        /* the start of a label first, then the start of any word in it
         * ("K" finds "9  KILL" in the signals menu) */
        for (i = 0; i < g_menu.n; i++)
            if ((int)strlen(g_menu.items[i].label) >= g_menu.jlen &&
                ieq_prefix(g_menu.items[i].label, g_menu.jump, g_menu.jlen)) {
                g_menu.sel = i;
                return UI_REQ_NONE;
            }
        for (i = 0; i < g_menu.n; i++) {
            const char *l = g_menu.items[i].label, *w;

            for (w = strchr(l, ' '); w; w = strchr(w + 1, ' '))
                if (w[1] != ' ' && (int)strlen(w + 1) >= g_menu.jlen &&
                    ieq_prefix(w + 1, g_menu.jump, g_menu.jlen)) {
                    g_menu.sel = i;
                    return UI_REQ_NONE;
                }
        }
        return UI_REQ_NONE;
    }

    b = keys_lookup(KCTX_MENU, key);
    if (!b)
        return UI_REQ_NONE;
    switch (b->action) {
    case A_M_UP:    menu_move(-1); break;
    case A_M_DOWN:  menu_move(1); break;
    case A_M_PGUP:  menu_move(-page); break;
    case A_M_PGDN:  menu_move(page); break;
    case A_M_FIRST: menu_move(-g_menu.n); break;
    case A_M_LAST:  menu_move(g_menu.n); break;
    case A_M_ACCEPT: return menu_accept(s);
    case A_M_CLOSE: g_mode = MODE_LIST; break;
    default: break;
    }
    return UI_REQ_NONE;
}

static void draw_menu(void)
{
    style_t ds = theme_style(ROLE_DEFAULT), ss = theme_style(ROLE_SELECTION);
    int i, lw = 0, w, h, rows, maxrows = g_rows - 1 - 2;
    rect_t box;

    for (i = 0; i < g_menu.n; i++) {
        int t = cv_text_width(g_menu.items[i].label);
        if (t > lw)
            lw = t;
    }
    w = lw + 6;                         /* border, mark, spaces */
    if (w < cv_text_width(g_menu.title) + 6)
        w = cv_text_width(g_menu.title) + 6;
    if (w > g_cols - 2)
        w = g_cols - 2;
    rows = g_menu.n < maxrows ? g_menu.n : maxrows;
    if (rows < 1)
        rows = 1;
    h = rows + 2;
    box = (rect_t){ (g_cols - w) / 2, (g_rows - 1 - h) / 2, w, h };
    if (box.y < 0)
        box.y = 0;

    if (g_menu.sel < g_menu.scroll)
        g_menu.scroll = g_menu.sel;
    if (g_menu.sel >= g_menu.scroll + rows)
        g_menu.scroll = g_menu.sel - rows + 1;
    if (g_menu.scroll > g_menu.n - rows)
        g_menu.scroll = g_menu.n - rows;
    if (g_menu.scroll < 0)
        g_menu.scroll = 0;

    draw_box(box, g_menu.title);
    for (i = 0; i < rows; i++) {
        int k = g_menu.scroll + i, y = box.y + 1 + i;
        const menu_item_t *it;
        style_t st;

        if (k >= g_menu.n)
            break;
        it = &g_menu.items[k];
        st = k == g_menu.sel ? ss : ds;
        cv_fill((rect_t){ box.x + 1, y, box.w - 2, 1 }, ' ', st);
        if (it->mark) {
            const char *m = glyph_check();

            if (g_menu.kind == MENU_SORT)
                m = columns_sort_desc() ? glyph_arrow_down() : glyph_arrow_up();
            cv_text(box.x + 2, y, 1, m, st);
        }
        cv_text(box.x + 4, y, box.w - 5, it->label, st);
    }
    {
        style_t bs = theme_style(ROLE_BORDER_FOCUS);

        if (g_menu.scroll > 0)
            cv_text(box.x + box.w - 3, box.y, 1, glyph_arrow_up(), bs);
        if (g_menu.scroll + rows < g_menu.n)
            cv_text(box.x + box.w - 3, box.y + box.h - 1, 1,
                    glyph_arrow_down(), bs);
    }
    g_menu.box = box;
    g_menu.rows = rows;
}

/* ------------------------------------------------------------------ */
/* help                                                                */
/* ------------------------------------------------------------------ */

enum { HL_BLANK, HL_HEAD, HL_ENTRY, HL_DIM };

typedef struct {
    int kind;
    const char *key, *text;
} hline_t;

#define HELP_MAX 128
static hline_t g_hl[HELP_MAX];
static int g_hcol[HELP_MAX], g_hrow[HELP_MAX];

static int help_add(int kind, const char *key, const char *text, int n)
{
    if (n < HELP_MAX)
        g_hl[n++] = (hline_t){ kind, key, text };
    return n;
}

/* Lines of the help: every documented binding by section, then the mouse. */
static int help_build(void)
{
    size_t nt, i;
    const keybind_t *t = keys_table(&nt);
    const char *sec = NULL;
    int n = 0;

    for (i = 0; i < nt; i++) {
        if (!t[i].help || t[i].ctx == KCTX_HELP)
            continue;
        if (t[i].section != sec) {
            if (n)
                n = help_add(HL_BLANK, NULL, NULL, n);
            n = help_add(HL_HEAD, NULL, t[i].section, n);
            sec = t[i].section;
        }
        n = help_add(t[i].action == A_RESERVED ? HL_DIM : HL_ENTRY,
                     t[i].keyname, t[i].help, n);
    }
    n = help_add(HL_BLANK, NULL, NULL, n);
    n = help_add(HL_HEAD, NULL, "Mouse", n);
    if (term_mouse_on()) {
        n = help_add(HL_ENTRY, "click", "Select a row, focus a panel", n);
        n = help_add(HL_ENTRY, "double click", "Process details (phase 5)", n);
        n = help_add(HL_ENTRY, "wheel", "Scroll the panel under the pointer", n);
        n = help_add(HL_ENTRY, "header click", "Sort by that column (again: invert)", n);
        n = help_add(HL_ENTRY, "left edge", "Mark / unmark (while the mark column shows)", n);
        n = help_add(HL_ENTRY, "watch block", "Select that process in the list", n);
        n = help_add(HL_ENTRY, "bar / menus", "Click an item to run or choose it", n);
        n = help_add(HL_ENTRY, "Shift+drag", "Select text (most terminals)", n);
    } else {
        n = help_add(HL_DIM, "off", "--no-mouse, mouse = off or a basic TERM", n);
    }
    return n;
}

/*
 * Column-major placement of n lines in columns of `rows` lines. A column
 * never starts with a blank line, and a section that fits in one column
 * is not split across two. Returns the columns used.
 */
static int help_place(int n, int rows)
{
    int i, col = 0, row = 0;

    for (i = 0; i < n; i++) {
        if (g_hl[i].kind == HL_HEAD && row > 0) {
            int len = 1;

            while (i + len < n && g_hl[i + len].kind != HL_BLANK &&
                   g_hl[i + len].kind != HL_HEAD)
                len++;
            if (row + len > rows && len <= rows)
                row = rows;             /* start it in the next column */
        }
        if (row >= rows) {
            col++;
            row = 0;
        }
        if (row == 0 && g_hl[i].kind == HL_BLANK && col > 0) {
            g_hcol[i] = -1;             /* skipped */
            continue;
        }
        g_hcol[i] = col;
        g_hrow[i] = row++;
    }
    return col + 1;
}

static void draw_help(void)
{
    int n = help_build(), i, kw = 0, tw = 0, cw, iw, ncols, rows, maxrows;
    int vis, w, h;
    rect_t box;

    for (i = 0; i < n; i++) {
        if (g_hl[i].key && cv_text_width(g_hl[i].key) > kw)
            kw = cv_text_width(g_hl[i].key);
        if (g_hl[i].text && cv_text_width(g_hl[i].text) > tw)
            tw = cv_text_width(g_hl[i].text);
    }
    cw = kw + 2 + tw;
    iw = g_cols - 4;                    /* border and one space each side */
    maxrows = g_rows - 1 - 2;
    if (iw < 10 || maxrows < 1)
        return;
    ncols = (iw + 3) / (cw + 3);
    if (ncols < 1)
        ncols = 1;
    if (cw > iw)
        cw = iw;

    /* fewest columns that show everything; else one scrolling column */
    rows = n;
    if (ncols > 1) {
        int c, ok = 0;

        for (c = 2; c <= ncols && !ok; c++) {
            int r = (n + c - 1) / c;

            while (help_place(n, r) > c)
                r++;
            if (r <= maxrows) {
                rows = r;
                ncols = c;
                ok = 1;
            }
        }
        if (!ok)
            ncols = 1;
    }
    if (ncols == 1)
        rows = n;
    help_place(n, rows);

    vis = rows < maxrows ? rows : maxrows;
    g_help_total = rows;
    g_help_rows = vis;
    if (g_help_scroll > rows - vis)
        g_help_scroll = rows - vis;
    if (g_help_scroll < 0)
        g_help_scroll = 0;

    w = ncols * cw + (ncols - 1) * 3 + 4;
    if (w > g_cols)
        w = g_cols;
    h = vis + 2;
    box = (rect_t){ (g_cols - w) / 2, (g_rows - 1 - h) / 2, w, h };
    if (box.y < 0)
        box.y = 0;
    draw_box(box, "Help");

    for (i = 0; i < n; i++) {
        int x, y;
        const hline_t *l = &g_hl[i];

        if (g_hcol[i] < 0 || l->kind == HL_BLANK)
            continue;
        y = g_hrow[i] - g_help_scroll;
        if (y < 0 || y >= vis)
            continue;
        y += box.y + 1;
        x = box.x + 2 + g_hcol[i] * (cw + 3);
        if (l->kind == HL_HEAD) {
            cv_text(x, y, cw, l->text, theme_style(ROLE_LABEL));
            continue;
        }
        cv_text(x, y, kw, l->key, theme_style(l->kind == HL_DIM ? ROLE_DIM
                                                               : ROLE_VALUE));
        if (cw > kw + 2)
            cv_text(x + kw + 2, y, cw - kw - 2, l->text,
                    theme_style(l->kind == HL_DIM ? ROLE_DIM : ROLE_DEFAULT));
    }
    if (rows > vis) {
        char pos[48];
        int pw;

        snprintf(pos, sizeof pos, " %d-%d/%d ", g_help_scroll + 1,
                 g_help_scroll + vis, rows);
        pw = cv_text_width(pos);
        cv_text(box.x + box.w - 2 - pw, box.y + box.h - 1, pw, pos,
                theme_style(ROLE_BORDER_FOCUS));
    }
}

static void help_scroll(int delta)
{
    g_help_scroll += delta;
    if (g_help_scroll > g_help_total - g_help_rows)
        g_help_scroll = g_help_total - g_help_rows;
    if (g_help_scroll < 0)
        g_help_scroll = 0;
}

/* ------------------------------------------------------------------ */
/* the frame                                                           */
/* ------------------------------------------------------------------ */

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
    g_nhits = 0;
    if (g_cols < UI_MIN_COLS || g_rows < UI_MIN_ROWS) {
        draw_too_small();
    } else {
        layout_auto_watch(watch_count() > 0);
        layout_compute((rect_t){ 0, 0, g_cols, g_rows - 1 }, s);
        layout_draw(s, g_focus);
        cv_junctions();
        draw_status();
        if (g_mode == MODE_MENU)
            draw_menu();
        else if (g_mode == MODE_HELP)
            draw_help();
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
/* actions                                                             */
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

static int panel_key(const snapshot_t *s, int key)
{
    panel_t *fp = layout_panel(g_focus);

    if (fp && fp->ops->key) {
        int r = fp->ops->key(fp, s, key);
        if (r > 0)
            return r;
    }
    return UI_REQ_NONE;
}

/*
 * Process actions (Space, x, F9, [ ], f, w, Left/Right): the focused panel
 * first if it is not the list and takes the key (the watch panel uses w),
 * else the focused process list, else the first one in the layout.
 */
static int proc_action(const snapshot_t *s, int key)
{
    panel_t *fp = layout_panel(g_focus), *pp = NULL;
    int i, r;

    if (fp && fp->ops != &PANEL_PROCS && fp->ops->key) {
        r = fp->ops->key(fp, s, key);
        if (r >= 0)
            return r;
    }
    if (fp && fp->ops == &PANEL_PROCS)
        pp = fp;
    for (i = 0; !pp && i < layout_npanels(); i++)
        if (layout_panel(i)->ops == &PANEL_PROCS)
            pp = layout_panel(i);
    if (!pp) {
        ui_message("there is no process list in this layout");
        return UI_REQ_NONE;
    }
    r = pp->ops->key(pp, s, key);
    return r > 0 ? r : UI_REQ_NONE;
}

static int sorted_msg(void)
{
    ui_message("sort: %s %s", columns_sort_col()->title,
               columns_sort_desc() ? "descending" : "ascending");
    return UI_REQ_RESORT;
}

static int sort_by(const char *id)
{
    columns_sort_by_id(id);
    return sorted_msg();
}

static void set_delay(double *delay, double d)
{
    if (d > 30.0)
        d = 30.0;
    if (d < 0.5)
        d = 0.5;
    *delay = d;
    g_delay_shown = d;
    ui_message("delay %.1fs", d);
}

static int list_action(const snapshot_t *s, const keybind_t *b, int key,
                       double *delay)
{
    switch (b->action) {
    case A_QUIT:        term_request_quit(); break;
    case A_HELP:        g_mode = MODE_HELP; g_help_scroll = 0; break;
    case A_FOCUS_NEXT:  cycle_focus(1); break;
    case A_FOCUS_PREV:  cycle_focus(-1); break;
    case A_PANEL:       return panel_key(s, key);
    case A_PROC:        return proc_action(s, key);
    case A_TREE:
        g_tree = !g_tree;
        refilter(s);
        ui_message(g_tree ? "tree view (Left / Right collapse and expand)"
                          : "flat list");
        break;
    case A_TREE_EXPAND:
        if (!g_tree) {
            ui_message("the tree view is off (t)");
            break;
        }
        tree_expand_all();
        refilter(s);
        ui_message("every node expanded");
        break;
    case A_CLEAR_MARKS:
        if (marks_count() > 0) {
            ui_message("%d mark%s cleared", marks_count(),
                       marks_count() == 1 ? "" : "s");
            marks_clear();
        } else {
            ui_message("nothing is marked (Space marks)");
        }
        break;
    case A_FORGET_DEAD:
        {
            int i, dead = 0;

            for (i = 0; i < watch_count(); i++)
                if (!watch_get(i)->alive)
                    dead++;
            watch_forget_dead();
            if (dead)
                ui_message("forgot %d exited process%s", dead,
                           dead == 1 ? "" : "es");
            else
                ui_message("no exited watched process to forget");
        }
        break;
    case A_FILTER:
        snprintf(g_edit, sizeof g_edit, "%s", view_text());
        g_elen = g_ecur = (int)strlen(g_edit);
        g_mode = MODE_FILTER;
        break;
    case A_CLEAR:
        if (view_text()[0]) {
            view_set_text("");
            refilter(s);
            ui_message("filter cleared");
        } else if (view_user(NULL)) {
            view_set_user(0, 0);
            refilter(s);
            ui_message("showing all users");
        }
        break;
    case A_USER:        open_menu(s, MENU_USER); break;
    case A_SORT_MENU:   open_menu(s, MENU_SORT); break;
    case A_CMDLINE:
        view_set_cmdline(!view_cmdline());
        if (view_text()[0])
            refilter(s);
        ui_message(view_cmdline() ? "command: full command line"
                                  : "command: process name");
        break;
    case A_KTHREADS:
        view_set_hide_kthreads(!view_hide_kthreads());
        refilter(s);
        ui_message(view_hide_kthreads() ? "kernel threads hidden"
                                        : "kernel threads shown");
        break;
    case A_SORT_PREV:   columns_sort_step(-1); return sort_by(columns_sort_col()->id);
    case A_SORT_NEXT:   columns_sort_step(1); return sort_by(columns_sort_col()->id);
    case A_SORT_INVERT: columns_sort_toggle(); return sorted_msg();
    case A_SORT_CPU:    return sort_by("cpu");
    case A_SORT_MEM:    return sort_by("mem");
    case A_SORT_TIME:   return sort_by("time");
    case A_SORT_PID:    return sort_by("pid");
    case A_PAUSE:
        g_paused = !g_paused;
        ui_message(g_paused ? "paused" : "resumed");
        break;
    case A_DELAY_UP:    set_delay(delay, *delay + 0.5); break;
    case A_DELAY_DOWN:  set_delay(delay, *delay - 0.5); break;
    case A_REDRAW:
        ui_invalidate();
        return UI_REQ_REFRESH;
    case A_SUSPEND:     term_request_suspend(); break;
    case A_RESERVED:
        ui_message("%s (%s): planned for a later version", b->help, b->keyname);
        break;
    default:
        break;
    }
    return UI_REQ_NONE;
}

/* ------------------------------------------------------------------ */
/* the filter line                                                     */
/* ------------------------------------------------------------------ */

static int prev_char(int i)
{
    if (i > 0)
        i--;
    while (i > 0 && (g_edit[i] & 0xC0) == 0x80)
        i--;
    return i;
}

static int next_char(int i)
{
    if (i < g_elen)
        i++;
    while (i < g_elen && (g_edit[i] & 0xC0) == 0x80)
        i++;
    return i;
}

static void edit_delete(int from, int to)
{
    if (to <= from)
        return;
    memmove(g_edit + from, g_edit + to, (size_t)(g_elen - to + 1));
    g_elen -= to - from;
    g_ecur = from;
}

static int filter_action(const snapshot_t *s, int action, int key)
{
    int i;

    switch (action) {
    case A_F_ACCEPT:
        g_mode = MODE_LIST;
        return UI_REQ_NONE;
    case A_F_CANCEL:
        g_elen = g_ecur = 0;
        g_edit[0] = '\0';
        g_mode = MODE_LIST;
        break;
    case A_F_BACKSPACE: edit_delete(prev_char(g_ecur), g_ecur); break;
    case A_F_DELETE:    edit_delete(g_ecur, next_char(g_ecur)); break;
    case A_F_ERASE:     edit_delete(0, g_elen); break;
    case A_F_ERASE_WORD:
        i = g_ecur;
        while (i > 0 && g_edit[i - 1] == ' ')
            i--;
        while (i > 0 && g_edit[i - 1] != ' ')
            i--;
        edit_delete(i, g_ecur);
        break;
    case A_F_LEFT:      g_ecur = prev_char(g_ecur); return UI_REQ_NONE;
    case A_F_RIGHT:     g_ecur = next_char(g_ecur); return UI_REQ_NONE;
    case A_F_HOME:      g_ecur = 0; return UI_REQ_NONE;
    case A_F_END:       g_ecur = g_elen; return UI_REQ_NONE;
    case A_PANEL:       return panel_key(s, key);
    default:            return UI_REQ_NONE;
    }
    /* the text changed: filter as you type */
    view_set_text(g_edit);
    refilter(s);
    return UI_REQ_NONE;
}

static int filter_key(const snapshot_t *s, int key)
{
    const keybind_t *b = keys_lookup(KCTX_FILTER, key);

    if (b)
        return filter_action(s, b->action, key);
    /* printable ASCII and UTF-8 bytes go into the text */
    if (key >= 0x20 && key < 0x100 && key != 0x7F) {
        if (g_elen < (int)sizeof g_edit - 1) {
            memmove(g_edit + g_ecur + 1, g_edit + g_ecur,
                    (size_t)(g_elen - g_ecur + 1));
            g_edit[g_ecur++] = (char)key;
            g_elen++;
            view_set_text(g_edit);
            refilter(s);
        }
    }
    return UI_REQ_NONE;
}

/* ------------------------------------------------------------------ */
/* mouse                                                               */
/* ------------------------------------------------------------------ */

/* A click on the bottom bar runs the item under it, as its first key. */
static int bar_click(const snapshot_t *s, int x, double *delay)
{
    int i;

    for (i = 0; i < g_nhits; i++) {
        const keybind_t *b = g_hits[i].b;

        if (x < g_hits[i].x0 || x >= g_hits[i].x1)
            continue;
        switch (b->ctx) {
        case KCTX_LIST:   return list_action(s, b, b->keys[0], delay);
        case KCTX_FILTER: return filter_action(s, b->action, b->keys[0]);
        case KCTX_MENU:   return b->action == A_NONE ? UI_REQ_NONE
                                                     : menu_key(s, b->keys[0]);
        case KCTX_HELP:
            if (b->action == A_NONE)
                g_mode = MODE_LIST;
            return UI_REQ_NONE;
        default:          return UI_REQ_NONE;
        }
    }
    return UI_REQ_NONE;
}

static int handle_mouse(const snapshot_t *s, const term_mouse_t *m,
                        double *delay)
{
    int wheel = m->button == MOUSE_WHEEL_UP || m->button == MOUSE_WHEEL_DOWN;
    int dir = m->button == MOUSE_WHEEL_UP ? -1 : 1;

    if (m->motion || !m->press || (!wheel && m->button != MOUSE_LEFT))
        return UI_REQ_NONE;
    if (g_cols < UI_MIN_COLS || g_rows < UI_MIN_ROWS)
        return UI_REQ_NONE;

    if (g_confirm.active) {
        if (!wheel) {
            g_confirm.active = 0;
            ui_message("signal cancelled");
        }
        return UI_REQ_NONE;
    }
    if (!wheel && m->y == g_rows - 1)
        return bar_click(s, m->x, delay);

    switch (g_mode) {
    case MODE_HELP:
        if (wheel)
            help_scroll(dir * WHEEL_ROWS);
        else
            g_mode = MODE_LIST;
        return UI_REQ_NONE;
    case MODE_MENU:
        {
            rect_t b = g_menu.box;
            int inside = m->x >= b.x && m->x < b.x + b.w &&
                         m->y >= b.y && m->y < b.y + b.h;

            if (wheel) {
                menu_move(dir);
                return UI_REQ_NONE;
            }
            if (!inside) {
                g_mode = MODE_LIST;
                return UI_REQ_NONE;
            }
            if (m->y > b.y && m->y < b.y + b.h - 1 &&
                g_menu.scroll + m->y - b.y - 1 < g_menu.n) {
                g_menu.sel = g_menu.scroll + m->y - b.y - 1;
                return menu_accept(s);
            }
            return UI_REQ_NONE;
        }
    case MODE_FILTER:
        if (!wheel)
            g_mode = MODE_LIST;         /* clicking elsewhere keeps it */
        break;
    default:
        break;
    }

    {
        int i = layout_panel_at(m->x, m->y);
        panel_t *p;

        if (i < 0)
            return UI_REQ_NONE;
        p = layout_panel(i);
        if (!wheel && focusable(i) && !p->folded)
            g_focus = i;
        if (p->ops->mouse) {
            int r = p->ops->mouse(p, s, m);
            return r > 0 ? r : UI_REQ_NONE;
        }
    }
    return UI_REQ_NONE;
}

/* ------------------------------------------------------------------ */
/* keys                                                                */
/* ------------------------------------------------------------------ */

int ui_handle_key(const snapshot_t *s, int key, double *delay)
{
    const keybind_t *b;

    if (key == KEY_MOUSE)
        return handle_mouse(s, term_mouse(), delay);

    if (g_confirm.active) {
        g_confirm.active = 0;
        if (key == 'y' || key == 'Y') {
            if (g_confirm.multi && marks_count() == 0)
                ui_message("the marked processes are gone, cancelled");
            else
                send_signal(g_confirm.sig, g_confirm.pid, g_confirm.starttime,
                            g_confirm.comm);
            return UI_REQ_REFRESH;
        }
        ui_message("signal cancelled");
        return UI_REQ_NONE;
    }

    /* these work everywhere, even while typing a filter */
    switch (key) {
    case 0x03:                  /* Ctrl-C (ISIG is off in raw mode) */
        term_request_quit();
        return UI_REQ_NONE;
    case 0x1A:                  /* Ctrl-Z: suspend */
        term_request_suspend();
        return UI_REQ_NONE;
    case 0x0C:                  /* Ctrl-L: collect and repaint */
        ui_invalidate();
        return UI_REQ_REFRESH;
    default:
        break;
    }
    if (key >= KEY_ALT(0))      /* Alt+key: nothing yet */
        return UI_REQ_NONE;

    switch (g_mode) {
    case MODE_HELP:
        b = keys_lookup(KCTX_HELP, key);
        switch (b ? b->action : A_NONE) {
        case A_H_UP:    help_scroll(-1); break;
        case A_H_DOWN:  help_scroll(1); break;
        case A_H_PGUP:  help_scroll(-(g_help_rows - 1)); break;
        case A_H_PGDN:  help_scroll(g_help_rows - 1); break;
        case A_H_FIRST: g_help_scroll = 0; break;
        case A_H_LAST:  help_scroll(g_help_total); break;
        default:        g_mode = MODE_LIST; break;     /* any other key */
        }
        return UI_REQ_NONE;
    case MODE_MENU:
        return menu_key(s, key);
    case MODE_FILTER:
        return filter_key(s, key);
    default:
        b = keys_lookup(KCTX_LIST, key);
        return b ? list_action(s, b, key, delay) : UI_REQ_NONE;
    }
}
