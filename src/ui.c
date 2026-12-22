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
#include "timeline.h"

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
#include "guard.h"
#include "keys.h"
#include "layout.h"
#include "marks.h"
#include "panel.h"
#include "procinfo.h"
#include "profile.h"
#include "setup.h"
#include "sysstats.h"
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
static int g_threads;           /* one row per thread (H) */
static int g_single;            /* actions ignore the marks (detail) */
static int g_detail_prev = -1;  /* focus before the detail overlay opened */

/* followed process (f) */
static struct {
    int pid;                    /* -1 = none */
    unsigned long long starttime;
    char comm[64];
} g_follow = { -1, 0, "" };

/* target of the open signals menu (no marks: one process) */
static struct {
    int multi;                  /* to every mark */
    int pid;
    unsigned long long starttime;
    char comm[64];
} g_sigtarget;

enum { MODE_LIST, MODE_FILTER, MODE_MENU, MODE_HELP, MODE_FORM };
static int g_mode;

/* the line being edited (the / filter, a rule, a ttl): UTF-8 bytes,
 * cursor as a byte offset, at most g_ecap - 1 bytes */
static char g_edit[GUARD_TEXT_MAX];
static int g_elen, g_ecur, g_ecap = VIEW_TEXT_MAX;
/* A UTF-8 character still arriving byte by byte (keys come one byte at
 * a time): its bytes so far and its length. */
static char g_upend[4];
static int g_upn, g_uneed;
/* Input dropped until the next frame is written (see ui_handle_key()). */
static int g_hold;

/* the rule form (R, a) and the ttl prompt (D) */
enum { FORM_RULE, FORM_TTL };
static struct {
    int kind;
    int pid;                    /* R: the process; 0 = typed from scratch */
    int multi;                  /* one rule per mark                      */
    unsigned long long rss;
    int tmpl;                   /* last template shown, -1 = none         */
    int ok;                     /* the text parses                        */
    char title[96];
    char err[160];
} g_form;

/* "Remove rule N?" waiting for y/N (the text guards against the rules
 * having changed in between) */
enum { ASK_RULE, ASK_PROFILE_SAVE, ASK_PROFILE_DELETE };
static struct {
    int active;
    int kind;                   /* ASK_*                                  */
    int idx;
    int unselect;               /* delete: mtoprc's "profile =" names it  */
    char text[GUARD_TEXT_MAX];  /* the rule, or the profile name          */
} g_ask;

/* guard ticks and the launched test (mtop ... -- CMD) */
static double g_guard_next;     /* mono() of the next tick, 0 = none yet  */
static unsigned long g_guard_sig; /* what the guard panel showed           */
static int g_guard_hinted;
static double g_guard_ttl = GUARD_TTL_DEFAULT;
static int g_child_pid, g_child_running;
static char g_child_sum[256];

/* background guards (g) */
#define REMOTE_MAX 16
static guard_remote_t g_remote[REMOTE_MAX];
static int g_remote_pid;        /* the one picked in the list            */

/* pop-up menus */
#define MENU_MAX 256
enum { MENU_USER, MENU_SORT, MENU_SIGNAL, MENU_GUARDS, MENU_GUARD_ACT,
       MENU_PROFILE };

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

/* profile names of the open profile menu (p) */
static char g_pnames[PROFILE_LIST_MAX][PROFILE_NAME_MAX];
static void menu_profiles(void);

/* help window */
static int g_help_scroll, g_help_rows, g_help_total;

/* phase 7: the config file, the settings as loaded (what W compares
 * against) and a border being dragged with the mouse */
static char g_cfg_file[512];    /* --config FILE, "" = default location */
enum { SK_LAYOUT, SK_COLUMNS, SK_SORT, SK_THEME, SK_DELAY, SK_TREE,
       SK_CMDLINE, SK_KTHREADS, SK_THREADS, SK_MOUSE, SK_ASCII, SK_COUNT };
static const char *const SAVE_KEYS[SK_COUNT] = {
    "layout", "columns", "sort", "theme", "delay", "tree", "cmdline",
    "hide_kthreads", "threads", "mouse", "ascii",
};
static char g_base[SK_COUNT][512];
/* color.<role> as loaded / last saved: the override spec, "" = none */
static char g_color_base[ROLE_COUNT][64];
static int g_drag_node = -1;

/* 1.1: profiles. The configuration last applied (a failed switch goes
 * back to it), the profile mtop started with (what W compares against
 * for the "profile" key of mtoprc), and the command-line settings that
 * describe the terminal (--colors, --ascii, --no-mouse): a switch keeps
 * them, everything else of the look comes from the profile. */
static config_t g_applied;
static char g_base_profile[PROFILE_NAME_MAX];
#define CLI_KEEP_MAX 4
static struct { char key[16]; char value[32]; } g_cli_keep[CLI_KEEP_MAX];
static int g_ncli_keep;
static double *g_delayp;        /* the loop's delay, during a key        */

static void color_value(int role, char *buf, size_t n)
{
    if (theme_role_custom(role))
        theme_role_spec(role, buf, n);
    else if (n)
        buf[0] = '\0';
}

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
    /* with threads, tree.c hangs each thread under its process (tgid) */
    return g_tree;
}

int ui_threads_mode(void)
{
    return g_threads;
}

void ui_act_single(int on)
{
    g_single = on != 0;
}

/* Marks the process actions apply to (none while acting on one alone). */
static int act_marks(void)
{
    return g_single ? 0 : marks_count();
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

/* Send sig now: to every mark (multi), else to pid. */
static void send_signal(int sig, int multi, int pid,
                        unsigned long long starttime, const char *comm)
{
    char name[32];

    sig_label(sig, name, sizeof name);
    if (multi && marks_count() > 0) {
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

static void ask_signal(int sig, int multi, const proc_t *q)
{
    if (!multi && !q)
        return;
    g_confirm.active = 1;
    g_confirm.sig = sig;
    g_confirm.multi = multi;
    g_confirm.pid = q ? q->pid : -1;
    g_confirm.starttime = q ? q->starttime : 0;
    snprintf(g_confirm.comm, sizeof g_confirm.comm, "%s", q ? q->comm : "");
}

void ui_ask_kill(const proc_t *q)
{
    ask_signal(SIGTERM, act_marks() > 0, q);
}

int ui_renice(const snapshot_t *s, const proc_t *q, int delta)
{
    int n = act_marks(), i, ok = 0, fail = 0, err = 0;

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

static void save_value(int k, char *buf, size_t n);

static int focusable(int i)
{
    panel_t *p = layout_panel(i);
    return p && p->ops->focusable;
}

/*
 * The part of a configuration that is "the look": glyphs, theme and
 * colours, columns, sort, layout, tree/threads and the view filters
 * (user, command line, kernel threads), the mouse and the delay shown.
 * Used at startup (live 0: a fresh layout) and by a profile switch at
 * run time (live 1: panels of the same kind keep their state, and the
 * typed / filter stays). Guard rules, watches and the guard ttl are not
 * part of it, so a switch never adds or removes rules.
 */
static int apply_look(const config_t *cfg, int batch, int live,
                      char *err, size_t errcap)
{
    char e[256];
    int i;

    glyphs_init(cfg->ascii);
    theme_init(batch ? LEVEL_NONE : theme_detect(cfg->colors));
    theme_clear_overrides();
    if (theme_set(cfg->theme) < 0) {
        snprintf(err, errcap, "theme: unknown theme '%s' (known: %s)",
                 cfg->theme, theme_names());
        return -1;
    }
    for (i = 0; i < cfg->ncolors_over; i++)
        if (theme_override(cfg->colors_over[i].role, cfg->colors_over[i].spec,
                           err, errcap) < 0)
            return -1;

    if (columns_configure(cfg->columns, e, sizeof e) < 0) {
        snprintf(err, errcap, "columns: %s", e);
        return -1;
    }
    if (columns_set_sort(cfg->sort, cfg->sort_desc, e, sizeof e) < 0) {
        snprintf(err, errcap, "sort: %s", e);
        return -1;
    }
    if ((live ? layout_load(cfg->layout, err, errcap)
              : layout_parse(cfg->layout, err, errcap)) < 0)
        return -1;

    g_tree = cfg->tree == CONFIG_ON;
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
    g_threads = cfg->threads == CONFIG_ON;
    term_set_mouse(!batch && term_mouse_wanted(cfg->mouse));
    g_delay_shown = cfg->delay;
    return 0;
}

/* What W compares against: the settings as they are now. */
static void reset_base(void)
{
    int i;

    for (i = 0; i < SK_COUNT; i++)
        save_value(i, g_base[i], sizeof g_base[i]);
    for (i = 0; i < ROLE_COUNT; i++)
        color_value(i, g_color_base[i], sizeof g_color_base[i]);
}

int ui_configure(const config_t *cfg, int batch, char *err, size_t errcap)
{
    int i;

    view_set_text("");
    if (apply_look(cfg, batch, 0, err, errcap) < 0)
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
    g_guard_ttl = cfg->guard_ttl > 0 ? cfg->guard_ttl : GUARD_TTL_DEFAULT;
    reset_base();
    memcpy(&g_applied, cfg, sizeof g_applied);
    snprintf(g_base_profile, sizeof g_base_profile, "%s", profile_active());
    return 0;
}

void ui_keep_cli_setting(const char *key, const char *value)
{
    if (g_ncli_keep >= CLI_KEEP_MAX || !key || !value)
        return;
    snprintf(g_cli_keep[g_ncli_keep].key, sizeof g_cli_keep[0].key, "%s", key);
    snprintf(g_cli_keep[g_ncli_keep].value, sizeof g_cli_keep[0].value, "%s",
             value);
    g_ncli_keep++;
}

void ui_set_config_file(const char *path)
{
    snprintf(g_cfg_file, sizeof g_cfg_file, "%s", path ? path : "");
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
    g_last = NULL;              /* the caller frees the snapshot next */
    detail_hide();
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

const char *ui_frame_data(size_t *n)
{
    *n = g_out.len;
    return g_out.data ? g_out.data : "";
}

/* Where the layout goes: the screen above the status line, or right of
 * the setup pane while it is open (w = 0 when the pane takes it all). */
static rect_t layout_area(void)
{
    if (setup_is_open()) {
        int pw = setup_pane_w(g_cols);

        if (pw >= g_cols)
            return (rect_t){ g_cols, 0, 0, g_rows - 1 };
        return (rect_t){ pw + 1, 0, g_cols - pw - 1, g_rows - 1 };
    }
    return (rect_t){ 0, 0, g_cols, g_rows - 1 };
}

unsigned ui_needs(void)
{
    unsigned need = 0;
    int i;

    if (g_threads)
        need |= PROC_NEED_THREADS;
    need |= view_needs();       /* e.g. the cgroup filter */
    if (g_batch)
        return need | columns_need_all();
    layout_auto_watch(watch_count() > 0);
    layout_auto_guard(guard_count() > 0 || g_child_pid > 0);
    /* what is visible depends on the rectangles of the current size */
    if (g_last && g_cols >= UI_MIN_COLS && g_rows >= UI_MIN_ROWS &&
        layout_area().w > 0)
        layout_compute(layout_area(), g_last);
    for (i = 0; i < layout_npanels(); i++) {
        panel_t *p = layout_panel(i);
        if (p->ops->needs)
            need |= p->ops->needs(p);
    }
    return need;
}

/* The view changed (filter, user, kthreads, tree): rebuild it (and the
 * tree order over it) and let the panels fix their selections. */
/*
 * Open every collapsed ancestor of pid so it gets a row in the tree.
 * Returns 1 if something was expanded. Linear lookups: only runs when a
 * followed process is hidden by a collapse.
 */
static int expand_ancestors(const snapshot_t *s, int pid)
{
    const proc_t *p = snap_find(s, pid, 0, 0);
    int steps, changed = 0;

    for (steps = 0; p && steps < 4 * TREE_DEPTH_MAX; steps++) {
        const proc_t *pp;

        if (p->ppid <= 0 || p->ppid == p->pid)
            break;
        pp = snap_find(s, p->ppid, 0, 0);
        if (!pp)
            break;
        if (tree_is_collapsed(pp->pid, pp->starttime)) {
            tree_set_collapsed(pp->pid, pp->starttime, 0);
            changed = 1;
        }
        p = pp;
    }
    return changed;
}

static void refilter(const snapshot_t *s)
{
    int i;

    view_build(s);
    if (ui_tree_mode()) {
        tree_build(s);
        /* a followed process stays visible: expand what hides it */
        if (g_follow.pid > 0 && tree_find_pid(s, g_follow.pid) < 0 &&
            view_find_pid(s, g_follow.pid) >= 0 &&
            expand_ancestors(s, g_follow.pid))
            tree_build(s);
    }
    for (i = 0; i < layout_npanels(); i++) {
        panel_t *p = layout_panel(i);
        if (p->ops->refreshed)
            p->ops->refreshed(p, s);
    }
}

static void menu_users(const snapshot_t *s);
static void remote_actions(int pid);
static void remote_act(int what);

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
    /* the detail is re-read at the same pace as the list (before the
     * sort: the pid lookups do not care about the order) */
    detail_refresh(s);
    ui_resort(s);
}

void ui_set_tree(const snapshot_t *s, int on)
{
    g_tree = on != 0;
    if (s)
        refilter(s);
}

void ui_set_cgroup(const snapshot_t *s, const char *path)
{
    view_set_cgroup(path);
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

        int n;

        if (c < 0x80) {
            dst[o++] = (c < 0x20 || c == 0x7F) ? '?' : (char)c;
            i++;
            continue;
        }
        /* a lone 0x80..0xFF byte is not passed on: 0x9B is CSI on a
         * terminal in 8-bit mode */
        n = cv_utf8_len(text + i);
        if (n == 0 || (c == 0xC2 && (unsigned char)text[i + 1] <= 0x9F) ||
            o + (size_t)n > cap - 1) {
            dst[o++] = '?';
            i += n ? (size_t)n : 1;
            continue;
        }
        memcpy(dst + o, text + i, (size_t)n);
        o += (size_t)n;
        i += (size_t)n;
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
    /* like top -H: in thread mode the counts are threads */
    snprintf(line, sizeof line,
             "%s: %zu total, %d running, %d sleeping, %d stopped, %d zombie",
             g_threads ? "Threads" : "Tasks",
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
    /* only when /proc hides something, so the usual output is unchanged */
    if (s->restricted & SNAP_RESTRICT_HIDEPID)
        batch_line("Note: /proc hidepid: only your processes are visible");
    if (s->restricted & SNAP_RESTRICT_NOSTAT)
        batch_line("Note: system stats unavailable (/proc/stat or meminfo)");
    if (s->ndenied > 0) {
        snprintf(line, sizeof line, "Note: %d process%s could not be read",
                 s->ndenied, s->ndenied == 1 ? "" : "es");
        batch_line(line);
    }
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

            if (ui_tree_mode() && strcmp(c->id, "command") == 0) {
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

/* The first of the candidates that fits in w cells, or NULL. */
static const char *fit_text(const char *const *c, int n, int w)
{
    int i;

    for (i = 0; i < n; i++)
        if (c[i][0] && cv_text_width(c[i]) <= w)
            return c[i];
    return NULL;
}

/* Below the minimum: a centered message instead of a clipped mess, as
 * long as it fits ("terminal too small", then the size and the minimum). */
static void draw_too_small(void)
{
    char sz[3][48];
    const char *const what[] = { "terminal too small", "too small",
                                 "small" };
    const char *const size[] = { sz[0], sz[1], sz[2] };
    const char *l1, *l2;
    style_t st = theme_style(ROLE_DEFAULT);
    int y;

    snprintf(sz[0], sizeof sz[0], "%dx%d, needs %dx%d", g_cols, g_rows,
             UI_MIN_COLS, UI_MIN_ROWS);
    snprintf(sz[1], sizeof sz[1], "%dx%d", g_cols, g_rows);
    sz[2][0] = '\0';
    l1 = fit_text(what, 3, g_cols);
    l2 = g_rows >= 2 ? fit_text(size, 3, g_cols) : NULL;
    if (!l1 && !l2)
        return;
    y = (g_rows - (l1 && l2 ? 2 : 1)) / 2;
    if (l1) {
        cv_text((g_cols - cv_text_width(l1)) / 2, y++, g_cols, l1, st);
    }
    if (l2)
        cv_text((g_cols - cv_text_width(l2)) / 2, y, g_cols, l2,
                theme_style(ROLE_DIM));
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
    return n > 0 ? cv_text_width_n(s, (size_t)n) : 0;
}

/* The edited text in [x, x+fw): scrolled so the cursor shows, with a
 * block cursor. */
static void draw_field(int x, int y, int fw, style_t st)
{
    style_t cur = theme_style(ROLE_SELECTION);
    int start = 0, cx;

    if (fw < 2)
        return;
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

            while (g_ecur + k < g_elen && k < 4 &&
                   (g_edit[g_ecur + k] & 0xC0) == 0x80)
                k++;
            memcpy(under, g_edit + g_ecur, (size_t)k);
            under[k] = '\0';
        }
        cv_text(cx, y, 2, under, cur);
    }
}

/* The / line: label, the field, and the editing hints on the right. */
static void draw_filter_line(int y, int right)
{
    style_t ks = theme_style(ROLE_STATUS_KEY);
    int x = 1, used, fw;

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
    draw_field(x, y, fw, theme_style(ROLE_STATUS));
}

/* The focused panel is a detail with a process in it. */
static int detail_focused(void)
{
    panel_t *fp = layout_panel(g_focus);

    return fp && fp->ops == &PANEL_DETAIL && detail_pid() > 0;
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
        snprintf(side, sizeof side, "%s%.1fs ", timeline_recording() ? "REC " : "", g_delay_shown);
    int alerts = timeline_alerts();
    if (alerts) {
        char tmp[64];
        snprintf(tmp, sizeof tmp, "F8 !%d  %s", alerts, side);
        snprintf(side, sizeof side, "%.39s", tmp);
    }
    /* the active profile, discreetly, when there is room for it */
    if (profile_active()[0] && g_cols >= 60) {
        char tmp[sizeof side + 24];

        snprintf(tmp, sizeof tmp, "%.16s %s", profile_active(), side);
        snprintf(side, sizeof side, "%.39s", tmp);
    }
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
    if (g_ask.active) {
        style_t a = theme_style(ROLE_ALERT);

        if (g_ask.kind == ASK_PROFILE_SAVE)
            snprintf(buf, sizeof buf, " Overwrite profile '%.40s' with the "
                     "current settings? [y/N] ", g_ask.text);
        else if (g_ask.kind == ASK_PROFILE_DELETE)
            snprintf(buf, sizeof buf, " Delete profile '%.40s'%s? [y/N] ",
                     g_ask.text, g_ask.unselect
                     ? " (and the profile line of mtoprc)" : "");
        else
            snprintf(buf, sizeof buf, " Remove rule %d (%.200s)? [y/N] ",
                     g_ask.idx + 1, g_ask.text);
        cv_fill((rect_t){ 0, y, g_cols, 1 }, ' ', a);
        cv_text(0, y, g_cols, buf, a);
        return;
    }
    if (g_mode == MODE_FILTER)
        draw_filter_line(y, right - 1);
    else if (g_mode == MODE_FORM)
        put_hints(KCTX_FORM, x, y, right - 1);
    else if (g_mode == MODE_LIST && g_msg[0] && mono() - g_msg_time < MSG_SECONDS)
        cv_text(x, y, right - x - 1, g_msg, st);
    else if (setup_is_open() && g_mode == MODE_LIST &&
             setup_ctx() == KCTX_SETUP_COLOR)
        put_hints(KCTX_SETUP_COLOR, x, y, right - 1);   /* owns every key */
    else if (setup_is_open() && g_mode == MODE_LIST) {
        int used;

        /* the tab's keys, then the ones of every tab */
        hints_level(KCTX_SETUP, (right - 1 - x) / 2, &used);
        put_hints(setup_ctx(), x, y, right - 1 - used);
        put_hints(KCTX_SETUP, right - 1 - used, y, right - 1);
    } else
        put_hints(g_mode == MODE_MENU ? KCTX_MENU
                  : g_mode == MODE_HELP ? KCTX_HELP
                  : detail_focused() ? KCTX_DETAIL : KCTX_LIST,
                  x, y, right - 1);
    if (right > x)
        cv_text(right, y, g_cols - right, side,
                theme_style(g_paused || alerts ? ROLE_ALERT : ROLE_STATUS));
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
    int nm = act_marks();

    if (nm == 0 && !q)
        return;
    g_sigtarget.multi = nm > 0;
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
    if (g_menu.kind == MENU_GUARDS) {
        remote_actions((int)it->value);
        return UI_REQ_NONE;
    }
    if (g_menu.kind == MENU_GUARD_ACT) {
        remote_act((int)it->value);
        return UI_REQ_NONE;
    }
    if (g_menu.kind == MENU_PROFILE) {
        char name[PROFILE_NAME_MAX];

        if (it->value >= 0 && it->value < PROFILE_LIST_MAX)
            memcpy(name, g_pnames[it->value], sizeof name);
        else
            name[0] = '\0';
        return ui_profile_switch(s, name, g_delayp);
    }
    if (g_menu.kind == MENU_SIGNAL) {
        int sig = (int)it->value;

        if (g_sigtarget.multi) {
            ask_signal(sig, 1, NULL);   /* several processes: ask first */
        } else if (g_sigtarget.pid > 0) {
            send_signal(sig, 0, g_sigtarget.pid, g_sigtarget.starttime,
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

#define HELP_MAX 256
static hline_t g_hl[HELP_MAX];
static int g_hcol[HELP_MAX], g_hrow[HELP_MAX];

static int help_add(int kind, const char *key, const char *text, int n)
{
    if (n < HELP_MAX)
        g_hl[n++] = (hline_t){ kind, key, text };
    return n;
}

/* The graph metric names for the help, wrapped at about 40 columns:
 * line `part` (0..2), "" past the end. Built once. */
static const char *help_metrics(int part)
{
    static char buf[3][64];
    static int built;
    int i, line = 0;

    if (!built) {
        built = 1;
        for (i = 0; i < hist_metrics(); i++) {
            size_t k = strlen(buf[line]), w = strlen(hist_name(i));

            if (k > 0 && k + 1 + w > 40 && line < 2)
                k = strlen(buf[++line]);
            if (k + 1 + w < sizeof buf[line])
                snprintf(buf[line] + k, sizeof buf[line] - k, "%s%s",
                         k ? " " : "", hist_name(i));
        }
    }
    return part >= 0 && part < 3 ? buf[part] : "";
}

/* Lines of the help: every documented binding by section, the mouse and
 * the layout words. */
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
        n = help_add(HL_ENTRY, "double click", "Detail of the process", n);
        n = help_add(HL_ENTRY, "wheel", "Scroll the panel under the pointer (detail too)", n);
        n = help_add(HL_ENTRY, "header click", "Sort by that column (again: invert)", n);
        n = help_add(HL_ENTRY, "left edge", "Mark / unmark (while the mark column shows)", n);
        n = help_add(HL_ENTRY, "watch block", "Select that process in the list", n);
        n = help_add(HL_ENTRY, "guard panel", "Click selects a rule; wheel scrolls the log", n);
        n = help_add(HL_ENTRY, "bar / menus", "Click an item to run or choose it", n);
        n = help_add(HL_ENTRY, "drag a border", "Resize (separator, or title row below)", n);
        n = help_add(HL_ENTRY, "setup screen", "Click tabs, rows and panels; the wheel moves", n);
        n = help_add(HL_ENTRY, "Shift+drag", "Select text (most terminals)", n);
    } else {
        n = help_add(HL_DIM, "off", "--no-mouse, mouse = off or a basic TERM", n);
    }
    n = help_add(HL_BLANK, NULL, NULL, n);
    n = help_add(HL_HEAD, NULL, "Layout (--layout, layout = in mtoprc)", n);
    n = help_add(HL_ENTRY, "panels", "header cpu mem topmem procs watch guard", n);
    n = help_add(HL_ENTRY, "", "detail disk net psi temp cgroups graph gpu", n);
    n = help_add(HL_ENTRY, "graph:M", "History of metric M (graph alone: cpu)", n);
    n = help_add(HL_ENTRY, "topmem:watch", "topmem, watch while watching processes", n);
    n = help_add(HL_ENTRY, "guard:auto", "Guard strip only while there are rules", n);
    for (i = 0; i < 3 && help_metrics((int)i)[0]; i++)
        n = help_add(HL_ENTRY, i ? "" : "metrics", help_metrics((int)i), n);
    n = help_add(HL_ENTRY, "presets", "--layout default, server or laptop", n);
    n = help_add(HL_ENTRY, "themes", "theme = dark, light or high-contrast", n);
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

    /* fewest columns that show everything; else as many columns as fit,
     * scrolling together */
    rows = n;
    if (ncols > 1) {
        int c, ok = 0, r = n;

        for (c = 2; c <= ncols && !ok; c++) {
            r = (n + c - 1) / c;
            while (help_place(n, r) > c)
                r++;
            if (r <= maxrows) {
                ncols = c;
                ok = 1;
            }
        }
        rows = r;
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
/* guard: rule form, ttl prompt, remove, background guards, ticks      */
/* ------------------------------------------------------------------ */

/* Rule templates (Tab in the form). With a process: its pid and twice its
 * RSS; without one, placeholders the user replaces. */
static const char *const TMPL_PID[] = {
    "pid:%d rss > %s for 5s -> term",
    "pid:%d rss > %s for 5s -> notify",
    "pid:%d cpu > 90%% for 10s -> notify",
    "pid:%d cpu > 90%% for 30s -> stop",
    "pid:%d mem > 50%% for 3s -> term, kill after 5s",
};
static const char *const TMPL_ANY[] = {
    "name:NAME rss > 1G for 5s -> term",
    "name:NAME cpu > 90% for 30s -> notify",
    "user:USER rss > 50% for 3s -> term, kill after 5s",
    "system memavail < 300M for 2s -> notify",
    "system memavail < 300M for 2s -> kill largest rss",
};
#define NTMPL 5

/* Twice rss, rounded up to a round figure: "600M", "2700M", "24G". */
static void rss_threshold(unsigned long long rss, char *b, size_t n)
{
    const unsigned long long M = 1ULL << 20, G = 1ULL << 30;
    unsigned long long t = rss * 2, step;

    if (t < M)
        t = M;
    if (t >= 10 * G) {
        snprintf(b, n, "%lluG", (t + G - 1) / G);
        return;
    }
    step = t >= G ? 100 * M : t >= 100 * M ? 10 * M : M;
    snprintf(b, n, "%lluM", (t + step - 1) / step * step / M);
}

/* "1h", "30m", "90s", "1.5s". */
static void fmt_ttl(char *b, size_t n, double secs)
{
    long v = (long)secs;

    if ((double)v != secs)
        snprintf(b, n, "%gs", secs);
    else if (v % 86400 == 0)
        snprintf(b, n, "%ldd", v / 86400);
    else if (v % 3600 == 0)
        snprintf(b, n, "%ldh", v / 3600);
    else if (v % 60 == 0)
        snprintf(b, n, "%ldm", v / 60);
    else
        snprintf(b, n, "%lds", v);
}

/* "3600", "90s", "30m", "2h", "1d"; 1 s to 7 days (as guard_ttl). */
static int parse_ttl(const char *t, double *out, char *err, size_t n)
{
    char *end;
    double v, mul = 1.0;

    while (*t == ' ')
        t++;
    if (!*t) {
        snprintf(err, n, "type a time: 3600, 90s, 30m, 2h or 1d");
        return -1;
    }
    v = strtod(t, &end);
    if (end == t || v != v) {
        snprintf(err, n, "not a number: '%.20s'", t);
        return -1;
    }
    switch (*end) {
    case 's': mul = 1.0; end++; break;
    case 'm': mul = 60.0; end++; break;
    case 'h': mul = 3600.0; end++; break;
    case 'd': mul = 86400.0; end++; break;
    default: break;
    }
    while (*end == ' ')
        end++;
    if (*end) {
        snprintf(err, n, "unexpected '%.20s' (units: s m h d)", end);
        return -1;
    }
    v *= mul;
    if (v < 1.0 || v > 604800.0) {
        snprintf(err, n, "the ttl must be between 1s and 7d");
        return -1;
    }
    *out = v;
    return 0;
}

static void edit_set(const char *text)
{
    g_upn = 0;
    snprintf(g_edit, sizeof g_edit, "%s", text);
    if ((int)strlen(g_edit) > g_ecap - 1)
        g_edit[g_ecap - 1] = '\0';
    g_elen = g_ecur = (int)strlen(g_edit);
}

/* Check the text as it is typed. */
static void form_validate(void)
{
    g_form.err[0] = '\0';
    if (g_form.kind == FORM_TTL) {
        double v;

        g_form.ok = parse_ttl(g_edit, &v, g_form.err, sizeof g_form.err) == 0;
        return;
    }
    if (!g_edit[0]) {
        g_form.ok = 0;              /* not an error yet: shown as a hint */
        return;
    }
    g_form.ok = guard_check(g_edit, g_form.err, sizeof g_form.err) == 0;
    if (!g_form.ok && !g_form.err[0])
        snprintf(g_form.err, sizeof g_form.err, "not a valid rule");
}

static void form_template(int dir)
{
    char thr[32], buf[GUARD_TEXT_MAX];

    g_form.tmpl = ((g_form.tmpl < 0 ? (dir > 0 ? -1 : 0) : g_form.tmpl) + dir
                   + NTMPL) % NTMPL;
    if (g_form.pid > 0) {
        rss_threshold(g_form.rss, thr, sizeof thr);
        snprintf(buf, sizeof buf, TMPL_PID[g_form.tmpl], g_form.pid, thr);
    } else {
        snprintf(buf, sizeof buf, "%s", TMPL_ANY[g_form.tmpl]);
    }
    edit_set(buf);
    form_validate();
}

void ui_rule_form(const proc_t *q)
{
    int nm = act_marks();

    memset(&g_form, 0, sizeof g_form);
    g_form.kind = FORM_RULE;
    g_form.multi = q && nm > 0;
    g_form.tmpl = -1;
    g_ecap = GUARD_TEXT_MAX;
    if (q) {
        g_form.pid = q->pid;
        g_form.rss = q->rss;
        if (nm > 0)
            snprintf(g_form.title, sizeof g_form.title,
                     "New rule for each of the %d marked processes", nm);
        else
            snprintf(g_form.title, sizeof g_form.title,
                     "New rule for %d (%.40s)", q->pid, q->comm);
        g_form.tmpl = NTMPL - 1;
        form_template(1);           /* the first template: rss -> term */
    } else {
        snprintf(g_form.title, sizeof g_form.title, "New guard rule");
        edit_set("");
        form_validate();
    }
    g_mode = MODE_FORM;
}

void ui_guard_detach_prompt(void)
{
    char t[32];
    int n = guard_count();

    if (n == 0) {
        ui_message("no rules to leave running (R on a process or a adds one)");
        return;
    }
    memset(&g_form, 0, sizeof g_form);
    g_form.kind = FORM_TTL;
    g_form.tmpl = -1;
    snprintf(g_form.title, sizeof g_form.title,
             "Leave %d rule%s running in the background for", n,
             n == 1 ? "" : "s");
    g_ecap = 32;
    fmt_ttl(t, sizeof t, g_guard_ttl);
    edit_set(t);
    form_validate();
    g_mode = MODE_FORM;
}

/* Enter in the rule form: one rule, or one per mark when the text still
 * starts with the "pid:N " it was opened with. */
static void form_add_rules(void)
{
    char sel[32], rule[GUARD_TEXT_MAX], err[160];
    size_t sl;
    int nm = g_form.multi ? marks_count() : 0, i, last = -1, ok = 0;

    snprintf(sel, sizeof sel, "pid:%d ", g_form.pid);
    sl = strlen(sel);
    if (g_form.pid > 0 && nm > 0 && strncmp(g_edit, sel, sl) == 0) {
        err[0] = '\0';
        for (i = 0; i < nm; i++) {
            const mark_t *m = marks_get(i);
            int idx;

            snprintf(rule, sizeof rule, "pid:%d %s", m->pid, g_edit + sl);
            idx = guard_add(rule, err, sizeof err);
            if (idx >= 0) {
                last = idx;
                ok++;
            } else {
                break;
            }
        }
        if (ok == 0) {
            snprintf(g_form.err, sizeof g_form.err, "%s", err);
            g_form.ok = 0;
            return;
        }
        if (ok < nm)
            ui_message("%d of %d rules added: %s", ok, nm, err);
        else
            ui_message("%d rules added, one per marked process%s", ok,
                       layout_shows_guard() ? ""
                       : " (add 'guard' to the layout to see them)");
    } else {
        last = guard_add(g_edit, err, sizeof err);
        if (last < 0) {
            snprintf(g_form.err, sizeof g_form.err, "%s", err);
            g_form.ok = 0;
            return;
        }
        ui_message("rule %d added%s%s", last + 1,
                   guard_dry_run() ? " (dry run: it only logs)" : "",
                   layout_shows_guard() ? ""
                   : "; add 'guard' to the layout to see it");
    }
    guard_panel_select(last);
    g_mode = MODE_LIST;
}

static void form_accept(void)
{
    if (g_form.kind == FORM_RULE) {
        form_validate();
        if (!g_form.ok) {
            if (!g_form.err[0])
                snprintf(g_form.err, sizeof g_form.err, "the rule is empty");
            return;
        }
        form_add_rules();
        return;
    }
    {
        double ttl;
        char err[160], t[32];
        int pid;

        if (parse_ttl(g_edit, &ttl, g_form.err, sizeof g_form.err) != 0) {
            g_form.ok = 0;
            return;
        }
        g_mode = MODE_LIST;
        fmt_ttl(t, sizeof t, ttl);
        pid = guard_detach(ttl, err, sizeof err);
        if (pid < 0)
            ui_message("could not leave the rules running: %s", err);
        else
            ui_message("rules left to background guard %d for at most %s; "
                       "g in the guard panel lists it", pid, t);
    }
}

static void draw_form(void)
{
    int w = g_cols - 2, h = 5, fw;
    rect_t box;
    const char *hint;

    if (w > 120)
        w = 120;
    box = (rect_t){ (g_cols - w) / 2, g_rows - 1 - h, w, h };
    draw_box(box, g_form.title);
    fw = box.w - 4;
    cv_fill((rect_t){ box.x + 2, box.y + 1, fw, 1 }, ' ',
            theme_style(ROLE_SELECTION_DIM));
    draw_field(box.x + 2, box.y + 1, fw, theme_style(ROLE_SELECTION_DIM));

    if (g_form.err[0])
        cv_text(box.x + 2, box.y + 2, fw, g_form.err,
                theme_style(ROLE_STATE_BAD));
    else if (g_form.ok)
        cv_text(box.x + 2, box.y + 2, fw,
                g_form.kind == FORM_TTL ? "ok: Enter leaves the rules running"
                : g_form.multi && marks_count() > 0 && g_form.pid > 0
                    ? "ok: Enter adds it for every marked process"
                    : "ok: Enter adds it", theme_style(ROLE_STATE_RUN));
    else
        cv_text(box.x + 2, box.y + 2, fw, "type a rule, or Tab for a template",
                theme_style(ROLE_DIM));

    if (g_form.kind == FORM_TTL) {
        hint = "s m h d units; it also ends when every process it matched is "
               "gone";
    } else {
        hint = "<selector> <metric> <op> <value> [for <time>] -> <action>"
               "   (see the README)";
    }
    cv_text(box.x + 2, box.y + 3, fw, hint, theme_style(ROLE_DIM));
}

void ui_guard_ask_remove(int i)
{
    guard_info_t g;

    if (guard_info(i, &g) != 0)
        return;
    g_ask.active = 1;
    g_ask.kind = ASK_RULE;
    g_ask.idx = i;
    snprintf(g_ask.text, sizeof g_ask.text, "%s", g.text);
}

static void profile_answer(int yes);

static void ask_answer(int yes)
{
    guard_info_t g;

    g_ask.active = 0;
    if (g_ask.kind != ASK_RULE) {
        profile_answer(yes);
        return;
    }
    if (!yes) {
        ui_message("rule kept");
        return;
    }
    if (guard_info(g_ask.idx, &g) != 0 || strcmp(g.text, g_ask.text) != 0) {
        ui_message("the rules changed meanwhile; nothing removed");
        return;
    }
    if (guard_remove(g_ask.idx) == 0)
        ui_message("rule removed: %s", g_ask.text);
    else
        ui_message("could not remove rule %d", g_ask.idx + 1);
}

static void menu_add(const char *label, long long value, int mark);

void ui_guard_remote_menu(void)
{
    int n = guard_remote_list(g_remote, REMOTE_MAX), i;
    double now = (double)time(NULL);

    if (n <= 0) {
        const char *dir = guard_state_dir();

        if (dir[0])
            ui_message("no guards running in the background (%s)", dir);
        else
            ui_message("no guards running in the background");
        return;
    }
    g_menu.kind = MENU_GUARDS;
    g_menu.title = "Background guards";
    g_menu.scroll = 0;
    g_menu.jlen = 0;
    g_menu.n = 0;
    g_menu.sel = 0;
    for (i = 0; i < n; i++) {
        char label[128], left[16];
        double rem = g_remote[i].started + g_remote[i].ttl - now;

        fmt_ttl(left, sizeof left, rem > 0 ? (double)(long)rem : 0.0);
        snprintf(label, sizeof label, "%-7d %2d rule%s  %s left  %.30s",
                 g_remote[i].pid, g_remote[i].nrules,
                 g_remote[i].nrules == 1 ? " " : "s", left,
                 g_remote[i].nrules > 0 ? g_remote[i].rules[0] : "");
        menu_add(label, g_remote[i].pid, 0);
    }
    g_mode = MODE_MENU;
}

static void remote_actions(int pid)
{
    g_remote_pid = pid;
    snprintf(g_menu.title_buf, sizeof g_menu.title_buf, "Guard %d", pid);
    g_menu.kind = MENU_GUARD_ACT;
    g_menu.title = g_menu.title_buf;
    g_menu.scroll = 0;
    g_menu.jlen = 0;
    g_menu.n = 0;
    g_menu.sel = 0;
    menu_add("Attach: stop it and bring its rules here", 1, 0);
    menu_add("Stop it", 2, 0);
    g_mode = MODE_MENU;
}

static void remote_act(int what)
{
    char err[160];
    int before = guard_count();

    if (what == 1) {
        if (guard_remote_attach(g_remote_pid, err, sizeof err) == 0)
            ui_message("guard %d attached: %d rule%s back here", g_remote_pid,
                       guard_count() - before,
                       guard_count() - before == 1 ? "" : "s");
        else
            ui_message("could not attach guard %d: %s", g_remote_pid, err);
    } else if (what == 2) {
        if (guard_remote_stop(g_remote_pid, err, sizeof err) == 0)
            ui_message("guard %d stopped", g_remote_pid);
        else
            ui_message("could not stop guard %d: %s", g_remote_pid, err);
    }
}

int ui_guard_child(int *running, const char **summary)
{
    if (running)
        *running = g_child_running;
    if (summary)
        *summary = g_child_sum;
    return g_child_pid;
}

/* Rules to run or a launched test to wait for. */
static int guard_active(void)
{
    if (g_child_pid == 0 && guard_child_pid() > 0) {
        g_child_pid = guard_child_pid();
        g_child_running = 1;
    }
    return guard_count() > 0 || g_child_running;
}

double ui_guard_due(void)
{
    if (g_batch || !guard_active()) {
        g_guard_next = 0.0;
        return 0.0;
    }
    /* never ticked yet: due at once (any time in the past will do) */
    return g_guard_next > 0.0 ? g_guard_next : 1e-9;
}

void ui_guard_kick(void)
{
    /* Zero means "due now" for ui_guard_due(). */
    g_guard_next = 0.0;
}

/* "HH:MM:SS text" -> "text" (the status line has no room for the time). */
static const char *no_time(const char *line)
{
    if (strlen(line) > 9 && line[2] == ':' && line[5] == ':' && line[8] == ' ')
        return line + 9;
    return line;
}

int ui_guard_tick(double now)
{
    char ev[GUARD_LINE_MAX], last[GUARD_LINE_MAX];
    int nev = 0, redraw = 0;
    double next;

    if (!guard_active()) {
        g_guard_next = 0.0;
        return 0;
    }
    /* also with no rules while a launched test runs: the engine may
     * sample it there (peak RSS and CPU for its summary) */
    next = guard_tick(now);
    if (next <= now)                    /* no rules, or the engine is late */
        next = now + guard_interval();
    g_guard_next = next;

    while (guard_take_event(ev, sizeof ev)) {
        memcpy(last, ev, sizeof last);
        nev++;
    }
    if (nev == 1)
        ui_message("guard: %s", no_time(last));
    else if (nev > 1)
        ui_message("guard: %d events; last: %s", nev, no_time(last));
    redraw |= nev > 0;

    if (g_child_running &&
        guard_child_reaped(g_child_sum, sizeof g_child_sum)) {
        g_child_running = 0;
        if (!g_child_sum[0])
            snprintf(g_child_sum, sizeof g_child_sum, "exited");
        ui_message("test %d: %s (q quits)", g_child_pid, g_child_sum);
        redraw = 1;
    }

    if (!g_guard_hinted && guard_count() > 0) {
        g_guard_hinted = 1;
        if (!layout_shows_guard() && nev == 0) {
            ui_message("%d guard rule%s running; add 'guard' to the layout "
                       "to see them", guard_count(),
                       guard_count() == 1 ? "" : "s");
            redraw = 1;
        }
    }
    if (layout_shows_guard()) {
        unsigned long sig = guard_panel_signature(now);

        if (sig != g_guard_sig) {
            g_guard_sig = sig;
            redraw = 1;
        }
    }
    return redraw;
}

static int has_area(int i)
{
    panel_t *p = layout_panel(i);

    return p && p->rect.w > 0 && p->rect.h > 0;
}

/* The focused panel lost its area (the guard strip closed, the detail
 * covered the list on a resize): move on, to the detail first. */
static void fix_focus(void)
{
    int i;

    if (g_focus < 0 || has_area(g_focus))
        return;
    if (layout_detail_hosted() >= 0 && has_area(layout_detail_panel())) {
        g_focus = layout_detail_panel();
        return;
    }
    for (i = 0; i < layout_npanels(); i++)
        if (layout_panel(i)->ops == &PANEL_PROCS && has_area(i)) {
            g_focus = i;
            return;
        }
    for (i = 0; i < layout_npanels(); i++)
        if (focusable(i) && has_area(i)) {
            g_focus = i;
            return;
        }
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
    } else if (timeline_active()) {
        timeline_draw();
    } else {
        rect_t area = layout_area();

        layout_auto_watch(watch_count() > 0);
        layout_auto_guard(guard_count() > 0 || g_child_pid > 0);
        if (area.w > 0) {
            layout_compute(area, s);
            fix_focus();
            layout_draw(s, g_focus);
        }
        if (setup_is_open()) {
            rect_t pane = { 0, 0, area.w > 0 ? area.x - 1 : g_cols,
                            g_rows - 1 };

            if (area.w > 0)
                cv_vline(area.x - 1, 0, g_rows - 1,
                         theme_style(ROLE_BORDER_FOCUS));
            setup_draw(s, pane, area);
        }
        cv_junctions();
        draw_status();
        if (g_mode == MODE_MENU)
            draw_menu();
        else if (g_mode == MODE_HELP)
            draw_help();
        else if (g_mode == MODE_FORM)
            draw_form();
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
    g_hold = 0;                 /* a frame went out: dialogs are on screen */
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

/* ------------------------------------------------------------------ */
/* process detail and threads                                          */
/* ------------------------------------------------------------------ */

/* Panel the overlay covers: the focused process list, else the first
 * one, else the focused panel. */
static int detail_host(void)
{
    panel_t *fp = layout_panel(g_focus);
    int i;

    if (fp && fp->ops == &PANEL_PROCS)
        return g_focus;
    for (i = 0; i < layout_npanels(); i++)
        if (layout_panel(i)->ops == &PANEL_PROCS)
            return i;
    if (fp && fp->ops != &PANEL_DETAIL && focusable(g_focus))
        return g_focus;
    return -1;
}

void ui_detail_open(const snapshot_t *s, const proc_t *q)
{
    int di = layout_detail_panel(), pid, tid = 0, r;
    unsigned long long st;

    if (!q) {
        ui_message("no process selected");
        return;
    }
    if (di < 0) {
        ui_message("this layout has no room for the detail (too many panels)");
        return;
    }
    pid = q->pid;
    st = q->starttime;
    if (g_threads) {
        /* a thread row: the detail of its process, the thread lit up */
        tid = q->pid;
        if (q->tgid > 0 && q->tgid != q->pid) {
            const proc_t *o = snap_find(s, q->tgid, 0, 0);

            pid = q->tgid;
            st = o ? o->starttime : proc_starttime(pid);
        }
    }
    r = detail_show(s, pid, st, tid);
    if (r == -1) {
        ui_message("out of memory for the detail");
        return;
    }
    if (r == -2) {
        ui_message("process %d (%s) exited", pid, q->comm);
        return;
    }
    if (layout_detail_is_overlay()) {
        if (layout_detail_hosted() < 0) {
            int host = detail_host();

            if (host < 0) {
                detail_hide();
                ui_message("no panel to show the detail in");
                return;
            }
            g_detail_prev = g_focus;
            layout_detail_host(host);
        }
        g_focus = di;
    }
}

void ui_detail_close(void)
{
    int host = layout_detail_hosted(), i;
    panel_t *fp = layout_panel(g_focus);

    detail_hide();
    if (host >= 0)
        layout_detail_host(-1);
    if (fp && fp->ops == &PANEL_DETAIL) {
        /* back where Enter was pressed, else to the list */
        if (g_detail_prev >= 0 && g_detail_prev < layout_npanels() &&
            layout_panel(g_detail_prev)->ops != &PANEL_DETAIL) {
            g_focus = g_detail_prev;
        } else {
            for (i = 0; i < layout_npanels(); i++)
                if (layout_panel(i)->ops == &PANEL_PROCS) {
                    g_focus = i;
                    break;
                }
        }
    }
    g_detail_prev = -1;
}

/* Enter: the selected process of the focused list or watch block. */
static void detail_from_focus(const snapshot_t *s)
{
    panel_t *fp = layout_panel(g_focus), *pp = NULL;
    const proc_t *q = NULL;
    int i;

    if (fp && fp->ops == &PANEL_DETAIL) {
        ui_detail_close();
        return;
    }
    if (fp && fp->ops == &PANEL_CGROUPS) {
        cgroups_enter(fp, s);
        return;
    }
    if (fp && fp->ops == &PANEL_WATCH) {
        const watch_t *w = NULL;

        for (i = 0; i < watch_count(); i++)
            if (watch_get(i)->pid == fp->sel_pid)
                w = watch_get(i);
        if (!w && watch_count() > 0)
            w = watch_get(0);
        if (!w) {
            ui_message("nothing is watched (w on a process)");
            return;
        }
        q = w->alive ? snap_find(s, w->pid, w->starttime, 0) : NULL;
        if (!q) {
            ui_message("watched process %d (%s) exited", w->pid, w->comm);
            return;
        }
        ui_detail_open(s, q);
        return;
    }
    if (fp && fp->ops == &PANEL_PROCS)
        pp = fp;
    for (i = 0; !pp && i < layout_npanels(); i++)
        if (layout_panel(i)->ops == &PANEL_PROCS)
            pp = layout_panel(i);
    if (!pp) {
        ui_message("there is no process list in this layout");
        return;
    }
    i = procs_row_of(s, pp->sel_pid);
    if (i >= 0)
        q = procs_row(s, (size_t)i);
    ui_detail_open(s, q);
}

/* H: threads on / off. Leaving thread mode, a selected thread becomes its
 * process. A new collection is needed either way. */
static void sel_threads_to_procs(const snapshot_t *s)
{
    int i;

    for (i = 0; s && i < layout_npanels(); i++) {
        panel_t *p = layout_panel(i);
        const proc_t *q;

        if (p->ops != &PANEL_PROCS || p->sel_pid <= 0)
            continue;
        q = snap_find(s, p->sel_pid, 0, 0);
        if (q && q->tgid > 0)
            p->sel_pid = q->tgid;
    }
}

static int toggle_threads(const snapshot_t *s)
{
    if (g_threads)
        sel_threads_to_procs(s);
    g_threads = !g_threads;
    ui_message(g_threads ? (g_tree ? "one row per thread (under its process)"
                                   : "one row per thread")
                         : "one row per process");
    return UI_REQ_REFRESH;
}

void ui_set_detail(const snapshot_t *s, int pid)
{
    const proc_t *q = pid > 0 ? snap_find(s, pid, 0, 0) : NULL;

    if (q)
        ui_detail_open(s, q);
    else
        ui_detail_close();
}

static int list_action(const snapshot_t *s, const keybind_t *b, int key,
                       double *delay)
{
    switch (b->action) {
    case A_QUIT:        term_request_quit(); break;
    case A_HEALTH:
        if (!timeline_health())
            ui_message("Health needs history (use --history 5)");
        break;
    case A_TIMELINE:
        if (!timeline_open())
            ui_message("History disabled (use --history 5)");
        break;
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
    case A_THREADS:
        return toggle_threads(s);
    case A_DETAIL:
        detail_from_focus(s);
        break;
    case A_DETAIL_ENV:
        detail_toggle_env();
        break;
    case A_DETAIL_CLOSE:
        ui_detail_close();
        break;
    case A_TREE_EXPAND:
        if (!ui_tree_mode()) {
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
            panel_t *fp = layout_panel(g_focus);
            int i, dead = 0;

            /* Del in the guard panel removes a rule */
            if (fp && fp->ops == &PANEL_GUARD)
                return panel_key(s, key);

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
        g_ecap = VIEW_TEXT_MAX;
        edit_set(view_text());
        g_mode = MODE_FILTER;
        break;
    case A_CLEAR:
        if (view_text()[0]) {
            view_set_text("");
            refilter(s);
            ui_message("filter cleared");
        } else if (view_cgroup()[0]) {
            view_set_cgroup("");
            refilter(s);
            ui_message("cgroup filter cleared");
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
    case A_GUARD_ADD:   ui_rule_form(NULL); break;
    case A_GUARD_DRY:
        guard_set_dry_run(!guard_dry_run());
        ui_message(guard_dry_run()
                   ? "dry run on: rules are checked and logged, nothing is done"
                   : "dry run off: rules act for real");
        break;
    case A_GUARD_DETACH: ui_guard_detach_prompt(); break;
    case A_SETUP:
        setup_open();
        setup_pick_panel(g_focus);
        ui_message("setup: changes apply at once; W saves, Esc closes");
        break;
    case A_SAVE:
        ui_save_config();
        break;
    case A_PROFILE:
        menu_profiles();
        break;
    case A_GROW:
        {
            char msg[128];

            layout_grow(g_focus, key == KEY_ALT_RIGHT ? 1
                        : key == KEY_ALT_LEFT ? -1 : 0,
                        key == KEY_ALT_DOWN ? 1 : key == KEY_ALT_UP ? -1 : 0,
                        msg, sizeof msg);
            ui_message("%s", msg);
        }
        break;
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

/* Editing keys shared by the filter line and the form: 1 if the text
 * changed, 0 if only the cursor moved, -1 if not an editing action. */
static int edit_action(int action)
{
    int i;

    g_upn = 0;
    switch (action) {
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
    case A_F_LEFT:      g_ecur = prev_char(g_ecur); return 0;
    case A_F_RIGHT:     g_ecur = next_char(g_ecur); return 0;
    case A_F_HOME:      g_ecur = 0; return 0;
    case A_F_END:       g_ecur = g_elen; return 0;
    default:            return -1;
    }
    return 1;
}

static int insert_bytes(const char *b, int n)
{
    if (g_elen + n > g_ecap - 1)
        return 0;
    memmove(g_edit + g_ecur + n, g_edit + g_ecur,
            (size_t)(g_elen - g_ecur + 1));
    memcpy(g_edit + g_ecur, b, (size_t)n);
    g_ecur += n;
    g_elen += n;
    return 1;
}

/*
 * Printable ASCII and UTF-8 characters go into the text; a byte that is
 * not part of valid UTF-8 (a stray continuation byte, a Latin-1 terminal
 * sending 0xBF for an inverted question mark) becomes '?', so the text
 * is always valid UTF-8. Returns 1 if the text changed.
 */
static int edit_insert(int key)
{
    int changed = 0;

    if (key < 0x20 || key >= 0x100 || key == 0x7F) {
        g_upn = 0;
        return 0;
    }
    if (g_upn > 0 && (key & 0xC0) != 0x80) {
        changed = insert_bytes("?", 1);         /* truncated sequence */
        g_upn = 0;
    }
    if (key < 0x80) {
        char c = (char)key;

        return insert_bytes(&c, 1) | changed;
    }
    if ((key & 0xC0) == 0x80) {
        if (g_upn == 0)
            return insert_bytes("?", 1);
        g_upend[g_upn++] = (char)key;
        if (g_upn < g_uneed)
            return changed;
        g_upn = 0;
        {
            char tmp[5];

            memcpy(tmp, g_upend, (size_t)g_uneed);
            tmp[g_uneed] = '\0';
            if (cv_utf8_len(tmp) != g_uneed ||
                ((unsigned char)tmp[0] == 0xC2 && (unsigned char)tmp[1] <= 0x9F))
                return insert_bytes("?", 1);    /* overlong, surrogate, C1 */
            return insert_bytes(tmp, g_uneed);
        }
    }
    g_uneed = key >= 0xC2 && key <= 0xDF ? 2
            : key >= 0xE0 && key <= 0xEF ? 3
            : key >= 0xF0 && key <= 0xF4 ? 4 : 0;
    if (g_uneed == 0)
        return insert_bytes("?", 1) | changed;  /* 0xC0, 0xC1, 0xF5.. */
    g_upend[0] = (char)key;
    g_upn = 1;
    return changed;
}

static int filter_action(const snapshot_t *s, int action, int key)
{
    switch (action) {
    case A_F_ACCEPT:
        g_mode = MODE_LIST;
        return UI_REQ_NONE;
    case A_F_CANCEL:
        g_elen = g_ecur = 0;
        g_edit[0] = '\0';
        g_mode = MODE_LIST;
        break;
    case A_PANEL:
        return panel_key(s, key);
    default:
        if (edit_action(action) <= 0)
            return UI_REQ_NONE;
        break;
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
    if (edit_insert(key)) {
        view_set_text(g_edit);
        refilter(s);
    }
    return UI_REQ_NONE;
}

/* The rule form and the ttl prompt: their own Enter / Esc / Tab, the
 * filter line's editing keys, validation after every change. */
static int form_action(int action, int key)
{
    const keybind_t *b;

    switch (action) {
    case A_E_ACCEPT: form_accept(); return UI_REQ_NONE;
    case A_E_CANCEL:
        g_mode = MODE_LIST;
        ui_message(g_form.kind == FORM_TTL ? "rules kept here" : "no rule added");
        return UI_REQ_NONE;
    case A_E_NEXT: case A_E_PREV:
        if (g_form.kind == FORM_RULE)
            form_template(action == A_E_NEXT ? 1 : -1);
        return UI_REQ_NONE;
    default:
        break;
    }
    b = keys_lookup(KCTX_FILTER, key);
    if (b && b->action != A_F_ACCEPT && b->action != A_F_CANCEL &&
        b->action != A_PANEL) {
        if (edit_action(b->action) > 0)
            form_validate();
        return UI_REQ_NONE;
    }
    if (edit_insert(key))
        form_validate();
    return UI_REQ_NONE;
}

static int form_key(int key)
{
    const keybind_t *b = keys_lookup(KCTX_FORM, key);

    return form_action(b ? b->action : A_NONE, key);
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
        case KCTX_LIST:
        case KCTX_DETAIL: return list_action(s, b, b->keys[0], delay);
        case KCTX_FILTER: return filter_action(s, b->action, b->keys[0]);
        case KCTX_FORM:   return b->action == A_NONE
                                 ? form_action(A_NONE, 0x15)    /* ^U */
                                 : form_action(b->action, b->keys[0]);
        case KCTX_MENU:   return b->action == A_NONE ? UI_REQ_NONE
                                                     : menu_key(s, b->keys[0]);
        case KCTX_HELP:
            if (b->action == A_NONE)
                g_mode = MODE_LIST;
            return UI_REQ_NONE;
        case KCTX_SETUP: case KCTX_SETUP_LAYOUT: case KCTX_SETUP_COLUMNS:
        case KCTX_SETUP_COLORS: case KCTX_SETUP_GENERAL: case KCTX_SETUP_LIST:
        case KCTX_SETUP_PROFILES:
        case KCTX_SETUP_COLOR:
            if (b->action == A_NONE)
                return UI_REQ_NONE;
            return setup_key(s, b->keys[0], delay);
        default:          return UI_REQ_NONE;
        }
    }
    return UI_REQ_NONE;
}

/*
 * Dragging a border: a press on an hsplit separator or on the first row of
 * the lower side of a vsplit starts it (the click still focuses that
 * panel); motion reports (asked for only now, DEC 1002) and the release
 * move the border. Terminals without 1002 still send the release, so the
 * border jumps there at the end.
 */
static int drag_mouse(const term_mouse_t *m)
{
    if (g_drag_node >= 0) {
        if (m->motion || !m->press || m->button == MOUSE_RELEASE) {
            if (layout_drag(g_drag_node, m->x, m->y) || !m->motion) {
                char sz[16];

                layout_split_size(g_drag_node, sz, sizeof sz);
                ui_message("%s %s", layout_node_vertical(g_drag_node)
                           ? "vsplit" : "hsplit", sz);
            }
            if (!m->motion) {
                g_drag_node = -1;
                term_mouse_drag(0);
            }
            return 1;
        }
        g_drag_node = -1;           /* another button: give up */
        term_mouse_drag(0);
    }
    if (m->press && !m->motion && m->button == MOUSE_LEFT &&
        g_mode == MODE_LIST && !g_confirm.active && !g_ask.active &&
        m->y < g_rows - 1 && m->x >= layout_area().x) {
        int node = layout_border_at(m->x, m->y);

        if (node >= 0) {
            int i = layout_panel_at(m->x, m->y);

            g_drag_node = node;
            term_mouse_drag(1);
            if (i >= 0 && focusable(i) && !layout_panel(i)->folded)
                g_focus = i;
            if (setup_is_open())
                setup_pick_panel(i >= 0 ? i : g_focus);
            ui_message("drag to resize");
            return 1;
        }
    }
    return 0;
}

static int handle_mouse(const snapshot_t *s, const term_mouse_t *m,
                        double *delay)
{
    int wheel = m->button == MOUSE_WHEEL_UP || m->button == MOUSE_WHEEL_DOWN;
    int dir = m->button == MOUSE_WHEEL_UP ? -1 : 1;

    if (g_cols < UI_MIN_COLS || g_rows < UI_MIN_ROWS)
        return UI_REQ_NONE;
    if (drag_mouse(m))
        return UI_REQ_NONE;
    if (m->motion || !m->press || (!wheel && m->button != MOUSE_LEFT))
        return UI_REQ_NONE;
    if (g_confirm.active) {
        if (!wheel) {
            g_confirm.active = 0;
            ui_message("signal cancelled");
        }
        return UI_REQ_NONE;
    }
    if (g_ask.active) {
        if (!wheel)
            ask_answer(0);
        return UI_REQ_NONE;
    }
    if (setup_is_open() && g_mode == MODE_LIST && m->y < g_rows - 1) {
        rect_t area = layout_area();

        if (area.w <= 0 || m->x < area.x - 1)
            return setup_mouse(s, m, delay);
        if (!wheel) {
            int i = layout_panel_at(m->x, m->y);

            if (i >= 0 && focusable(i) && !layout_panel(i)->folded)
                g_focus = i;
            if (i >= 0)
                setup_pick_panel(i);
            return UI_REQ_NONE;
        }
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
    case MODE_FORM:
        return UI_REQ_NONE;             /* Enter or Esc close it */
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

/* The confirmation dialog on screen, if any: a signal sent or a rule
 * removed by the next key. */
static int open_dialog(void)
{
    if (g_confirm.active)
        return 1;
    if (g_ask.active)
        return 2;
    if (g_mode == MODE_MENU && g_menu.kind == MENU_SIGNAL)
        return 3;
    return 0;
}

static int handle_key(const snapshot_t *s, int key, double *delay);

/*
 * Keys typed ahead of a confirmation (a paste of "xy", F9 then Enter in
 * one read) must not answer a dialog the user has not seen: once a key
 * opens one, the keys after it are dropped until the next frame is out.
 */
int ui_handle_key(const snapshot_t *s, int key, double *delay)
{
    int before, after, req;

    if (g_hold && key != 0x03)  /* Ctrl-C still quits */
        return UI_REQ_NONE;
    g_delayp = delay;
    before = open_dialog();
    req = handle_key(s, key, delay);
    after = open_dialog();
    if (after != 0 && after != before)
        g_hold = 1;
    return req;
}

static int handle_key(const snapshot_t *s, int key, double *delay)
{
    const keybind_t *b;

    if (timeline_active() && key != 0x03 && key != 0x1A) {
        timeline_request_t req;
        const proc_t *q;

        switch (timeline_key(key, &req)) {
        case TIMELINE_PROCESS:
            q = snap_find(s, req.pid, req.start, 0);
            if (!q || proc_starttime(req.pid) != req.start) {
                timeline_locate(req.pid, req.start);
                break;
            }
            timeline_close();
            ui_detail_open(s, q);
            break;
        case TIMELINE_RULE:
            timeline_close();
            ui_rule_form(NULL);
            edit_set(req.rule);
            form_validate();
            break;
        }
        return UI_REQ_NONE;
    }
    if (key == KEY_MOUSE)
        return handle_mouse(s, term_mouse(), delay);

    if (g_confirm.active) {
        g_confirm.active = 0;
        if (key == 'y' || key == 'Y') {
            if (g_confirm.multi && marks_count() == 0)
                ui_message("the marked processes are gone, cancelled");
            else
                send_signal(g_confirm.sig, g_confirm.multi, g_confirm.pid,
                            g_confirm.starttime, g_confirm.comm);
            return UI_REQ_REFRESH;
        }
        ui_message("signal cancelled");
        return UI_REQ_NONE;
    }
    if (g_ask.active) {
        ask_answer(key == 'y' || key == 'Y');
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
    case MODE_FORM:
        return form_key(key);
    default:
        if (setup_is_open())
            return setup_key(s, key, delay);
        b = detail_focused() ? keys_lookup(KCTX_DETAIL, key) : NULL;
        if (!b)
            b = keys_lookup(KCTX_LIST, key);
        return b ? list_action(s, b, key, delay) : UI_REQ_NONE;
    }
}

/* ------------------------------------------------------------------ */
/* phase 7: setup services, saving                                     */
/* ------------------------------------------------------------------ */

void ui_layout_edited(void)
{
    int f = layout_remap(g_focus);

    g_drag_node = -1;
    term_mouse_drag(0);
    g_detail_prev = layout_remap(g_detail_prev);
    g_focus = f >= 0 ? f : -1;
    /* a detail shown in a panel that went away, with no overlay open */
    if (detail_pid() > 0 && layout_detail_is_overlay() &&
        layout_detail_hosted() < 0) {
        detail_hide();
        if (g_focus < 0 || layout_panel(g_focus)->ops == &PANEL_DETAIL)
            g_focus = -1;
    }
    if (g_focus < 0 || !focusable(g_focus)) {
        int i;

        g_focus = -1;
        for (i = 0; i < layout_npanels() && g_focus < 0; i++)
            if (layout_panel(i)->ops == &PANEL_PROCS)
                g_focus = i;
        for (i = 0; i < layout_npanels() && g_focus < 0; i++)
            if (focusable(i) && layout_panel(i)->ops != &PANEL_DETAIL)
                g_focus = i;
    }
    if (g_last)
        refilter(g_last);
}

static const char *on_off(int on)
{
    return on ? "on" : "off";
}

/* The value of SAVE_KEYS[k] now, as mtoprc would hold it. */
static void save_value(int k, char *buf, size_t n)
{
    const column_t *c;

    buf[0] = '\0';
    switch (k) {
    case SK_LAYOUT:
        if (layout_preset_name())
            snprintf(buf, n, "%s", layout_preset_name());
        else if (layout_to_string(buf, n) < 0)
            buf[0] = '\0';
        break;
    case SK_COLUMNS:
        columns_spec(buf, n);
        break;
    case SK_SORT:
        c = columns_sort_col();
        snprintf(buf, n, "%s%s", columns_sort_desc() == c->desc ? ""
                 : columns_sort_desc() ? "-" : "+", c->id);
        break;
    case SK_THEME:    snprintf(buf, n, "%s", theme_name()); break;
    case SK_DELAY:    snprintf(buf, n, "%g", g_delay_shown); break;
    case SK_TREE:     snprintf(buf, n, "%s", on_off(g_tree)); break;
    case SK_CMDLINE:  snprintf(buf, n, "%s", on_off(view_cmdline())); break;
    case SK_KTHREADS: snprintf(buf, n, "%s", on_off(view_hide_kthreads())); break;
    case SK_THREADS:  snprintf(buf, n, "%s", on_off(g_threads)); break;
    case SK_MOUSE:    snprintf(buf, n, "%s", on_off(term_mouse_on())); break;
    case SK_ASCII:    snprintf(buf, n, "%s", on_off(glyphs_ascii())); break;
    default:          break;
    }
}

/*
 * W. What is written: every setting whose value differs from the one mtop
 * started with (mtoprc plus the command line) or from the last successful
 * save - that is, what was changed here, and only that. A command-line
 * option that was not touched is not written into the file, and a value
 * changed and changed back is not written either. The same goes for the
 * colours edited in the setup screen: a role whose override changed gets
 * its color.<role> line (in place, or appended), and one whose override
 * was dropped loses it. Other lines of mtoprc (comments, rules, other
 * color.* lines) are left alone by config_write_keys().
 */
void ui_save_config(void)
{
    static char vals[SK_COUNT][512], cvals[ROLE_COUNT][64];
    static char ckeys[ROLE_COUNT][48];
    const char *keys[SK_COUNT + ROLE_COUNT], *values[SK_COUNT + ROLE_COUNT];
    char path[512], err[256], names[160];
    const char *file = g_cfg_file[0] ? g_cfg_file : NULL;
    size_t len = 0;
    int i, n = 0, ncol = 0, nprof = 0;

    names[0] = '\0';
    for (i = 0; i < SK_COUNT; i++) {
        save_value(i, vals[i], sizeof vals[i]);
        if (strcmp(vals[i], g_base[i]) == 0 || !vals[i][0])
            continue;
        keys[n] = SAVE_KEYS[i];
        values[n] = vals[i];
        n++;
        if (len < sizeof names)
            len += (size_t)snprintf(names + len, sizeof names - len, "%s%s",
                                    len ? " " : "", SAVE_KEYS[i]);
    }
    for (i = 0; i < ROLE_COUNT; i++) {
        color_value(i, cvals[i], sizeof cvals[i]);
        if (strcmp(cvals[i], g_color_base[i]) == 0)
            continue;
        snprintf(ckeys[i], sizeof ckeys[i], "color.%s", theme_role_name(i));
        keys[n] = ckeys[i];
        values[n] = cvals[i][0] ? cvals[i] : NULL;      /* NULL removes */
        n++;
        ncol++;
    }
    /* the profile chosen here (p) becomes the one mtoprc starts with */
    if (strcmp(profile_active(), g_base_profile) != 0) {
        keys[n] = "profile";
        values[n] = profile_active()[0] ? profile_active() : NULL;
        n++;
        nprof = 1;
    }
    if (ncol && len < sizeof names) {
        if (ncol == 1) {
            const char *k = keys[n - 1];

            len += (size_t)snprintf(names + len, sizeof names - len, "%s%s",
                                    len ? " " : "", k);
        } else {
            len += (size_t)snprintf(names + len, sizeof names - len,
                                    "%s%d colors", len ? " " : "", ncol);
        }
    }
    if (nprof && len < sizeof names)
        len += (size_t)snprintf(names + len, sizeof names - len, "%sprofile",
                                len ? " " : "");
    if (!config_path(file, path, sizeof path, err, sizeof err)) {
        ui_message("cannot save: %s", err);
        return;
    }
    if (n == 0) {
        ui_message("nothing changed to save (%s)", path);
        return;
    }
    if (config_write_keys(file, keys, values, n, err, sizeof err) < 0) {
        ui_message("cannot save to %s: %s", path, err);
        return;
    }
    for (i = 0; i < SK_COUNT; i++)
        memcpy(g_base[i], vals[i], sizeof g_base[i]);
    for (i = 0; i < ROLE_COUNT; i++)
        memcpy(g_color_base[i], cvals[i], sizeof g_color_base[i]);
    if (nprof)
        snprintf(g_base_profile, sizeof g_base_profile, "%s",
                 profile_active());
    ui_message("saved %s to %s", names, path);
}

/* ------------------------------------------------------------------ */
/* 1.1: profiles                                                       */
/* ------------------------------------------------------------------ */

/*
 * Switch to profile name ("" or NULL: none, mtoprc alone) at run time:
 * defaults, mtoprc, the profile, then the command-line settings kept by
 * ui_keep_cli_setting(). Only the look changes (apply_look()); guard
 * rules in the profile are not added and none are removed. On an error
 * the previous configuration is put back.
 */
int ui_profile_switch(const snapshot_t *s, const char *name, double *delay)
{
    static config_t c, base;
    char err[512], e2[512];
    const char *file = g_cfg_file[0] ? g_cfg_file : NULL;
    int i, had_threads = g_threads, extra = 0;

    if (!name)
        name = "";
    if (profile_load(&c, file, name[0] ? name : NULL, err, sizeof err) < 0) {
        char *nl = strchr(err, '\n');

        if (nl)
            *nl = '\0';
        ui_message("profile: %s", err);
        return UI_REQ_NONE;
    }
    /* rule lines of the profile itself (mtoprc's are counted in c too) */
    if (name[0] && profile_load(&base, file, NULL, e2, sizeof e2) == 0)
        extra = c.nrules - base.nrules;
    for (i = 0; i < g_ncli_keep; i++)
        config_set(&c, g_cli_keep[i].key, g_cli_keep[i].value, e2, sizeof e2);
    if (had_threads && c.threads != CONFIG_ON)
        sel_threads_to_procs(s);
    if (apply_look(&c, 0, 1, err, sizeof err) < 0) {
        char *nl = strchr(err, '\n');

        if (nl)
            *nl = '\0';
        apply_look(&g_applied, 0, 1, e2, sizeof e2);
        ui_layout_edited();
        ui_invalidate();
        ui_message("profile %s: %s (settings unchanged)",
                   name[0] ? name : "(none)", err);
        return UI_REQ_REFRESH | UI_REQ_RESORT;
    }
    memcpy(&g_applied, &c, sizeof g_applied);
    profile_set_active(name);
    if (delay)
        *delay = c.delay;
    reset_base();
    ui_layout_edited();
    ui_invalidate();
    if (!name[0])
        ui_message("no profile: mtoprc settings (guard rules unchanged)");
    else if (extra > 0)
        ui_message("profile %s (guard rules unchanged: its %d rule%s only "
                   "apply at startup)", name, extra, extra == 1 ? "" : "s");
    else
        ui_message("profile %s (guard rules unchanged)", name);
    return UI_REQ_REFRESH | UI_REQ_RESORT;
}

/*
 * Write the current look into profile name: every SAVE_KEYS value and
 * every colour override, and the colour lines of roles that have none
 * removed, so the profile reproduces what is on screen. Other lines of
 * the file (comments, rule lines, user =) are kept.
 */
static int profile_write(const char *name)
{
    static char vals[SK_COUNT][512], cvals[ROLE_COUNT][64];
    static char ckeys[ROLE_COUNT][48];
    const char *keys[SK_COUNT + ROLE_COUNT], *values[SK_COUNT + ROLE_COUNT];
    char err[256], path[512];
    int i, n = 0;

    for (i = 0; i < SK_COUNT; i++) {
        save_value(i, vals[i], sizeof vals[i]);
        if (!vals[i][0])
            continue;
        keys[n] = SAVE_KEYS[i];
        values[n++] = vals[i];
    }
    for (i = 0; i < ROLE_COUNT; i++) {
        color_value(i, cvals[i], sizeof cvals[i]);
        snprintf(ckeys[i], sizeof ckeys[i], "color.%s", theme_role_name(i));
        keys[n] = ckeys[i];
        values[n++] = cvals[i][0] ? cvals[i] : NULL;
    }
    if (profile_save(name, keys, values, n, err, sizeof err) < 0) {
        ui_message("cannot save profile %s: %s", name, err);
        return -1;
    }
    profile_path(name, path, sizeof path, err, sizeof err);
    profile_set_active(name);
    ui_message("saved the current settings as profile %s (%s)", name, path);
    setup_profiles_changed();
    return 0;
}

void ui_profile_ask_save(const char *name)
{
    char path[512], err[256];

    if (!profile_name_ok(name)) {
        ui_message("bad profile name '%s': letters, digits . _ - "
                   "(not first .), at most %d", name ? name : "",
                   PROFILE_NAME_MAX - 1);
        return;
    }
    if (!profile_path(name, path, sizeof path, err, sizeof err)) {
        ui_message("profile: %s", err);
        return;
    }
    if (access(path, F_OK) != 0) {
        profile_write(name);
        return;
    }
    g_ask.active = 1;
    g_ask.kind = ASK_PROFILE_SAVE;
    g_ask.unselect = 0;
    snprintf(g_ask.text, sizeof g_ask.text, "%s", name);
}

void ui_profile_ask_delete(const char *name)
{
    static config_t c;
    char err[256];
    const char *file = g_cfg_file[0] ? g_cfg_file : NULL;

    if (!profile_name_ok(name)) {
        ui_message("no profile selected");
        return;
    }
    /* mtoprc starting with it would make the next start fail */
    config_defaults(&c);
    g_ask.unselect = config_load_ex(&c, file, 1, err, sizeof err) == 0 &&
                     strcmp(c.profile, name) == 0;
    g_ask.active = 1;
    g_ask.kind = ASK_PROFILE_DELETE;
    snprintf(g_ask.text, sizeof g_ask.text, "%s", name);
}

static void profile_answer(int yes)
{
    char err[256];
    const char *file = g_cfg_file[0] ? g_cfg_file : NULL;
    const char *name = g_ask.text;

    if (!yes) {
        ui_message("profile %s kept as it was", name);
        return;
    }
    if (g_ask.kind == ASK_PROFILE_SAVE) {
        profile_write(name);
        return;
    }
    if (profile_delete(name, err, sizeof err) < 0) {
        ui_message("cannot delete profile %s: %s", name, err);
        setup_profiles_changed();
        return;
    }
    if (g_ask.unselect) {
        static const char *const k[1] = { "profile" };
        static const char *const v[1] = { NULL };

        if (config_write_keys(file, k, v, 1, err, sizeof err) < 0)
            ui_message("profile %s deleted, but mtoprc still selects it: %s",
                       name, err);
        else
            g_base_profile[0] = '\0';
    }
    if (strcmp(profile_active(), name) == 0) {
        profile_set_active("");
        ui_message("profile %s deleted (its settings stay until you switch)",
                   name);
    } else {
        ui_message("profile %s deleted", name);
    }
    setup_profiles_changed();
}

/* p: the quick profile menu. value -1 = none, else an index in g_pnames. */
static void menu_profiles(void)
{
    int n = profile_list(g_pnames, PROFILE_LIST_MAX), i;
    const char *act = profile_active();

    g_menu.kind = MENU_PROFILE;
    g_menu.title = "Profile (guard rules stay)";
    g_menu.scroll = 0;
    g_menu.jlen = 0;
    g_menu.n = 0;
    g_menu.sel = 0;
    menu_add("(none)  mtoprc only", -1, !act[0]);
    for (i = 0; i < n; i++) {
        menu_add(g_pnames[i], i, strcmp(g_pnames[i], act) == 0);
        if (strcmp(g_pnames[i], act) == 0)
            g_menu.sel = g_menu.n - 1;
    }
    g_mode = MODE_MENU;
    if (n == 0)
        ui_message("no saved profiles yet: S, then the Profiles tab, n");
}

const char *ui_option_label(int opt)
{
    static const char *const L[OPT_COUNT] = {
        "Refresh delay", "Tree view", "Full command line",
        "Hide kernel threads", "One row per thread", "Mouse", "ASCII only",
    };

    return opt >= 0 && opt < OPT_COUNT ? L[opt] : "";
}

const char *ui_option_value(int opt, char *buf, size_t n)
{
    switch (opt) {
    case OPT_DELAY:    snprintf(buf, n, "%.1fs", g_delay_shown); break;
    case OPT_TREE:     snprintf(buf, n, "%s", on_off(g_tree)); break;
    case OPT_CMDLINE:  snprintf(buf, n, "%s", on_off(view_cmdline())); break;
    case OPT_KTHREADS: snprintf(buf, n, "%s", on_off(view_hide_kthreads())); break;
    case OPT_THREADS:  snprintf(buf, n, "%s", on_off(g_threads)); break;
    case OPT_MOUSE:    snprintf(buf, n, "%s", on_off(term_mouse_on())); break;
    case OPT_ASCII:    snprintf(buf, n, "%s", on_off(glyphs_ascii())); break;
    default:           buf[0] = '\0'; break;
    }
    return buf;
}

int ui_option_change(const snapshot_t *s, int opt, int dir, double *delay)
{
    switch (opt) {
    case OPT_DELAY:
        set_delay(delay, *delay + (dir < 0 ? -0.5 : 0.5));
        break;
    case OPT_TREE:
        g_tree = !g_tree;
        refilter(s);
        break;
    case OPT_CMDLINE:
        view_set_cmdline(!view_cmdline());
        if (view_text()[0])
            refilter(s);
        break;
    case OPT_KTHREADS:
        view_set_hide_kthreads(!view_hide_kthreads());
        refilter(s);
        break;
    case OPT_THREADS:
        return toggle_threads(s);
    case OPT_MOUSE:
        term_set_mouse(!term_mouse_on());
        ui_message(term_mouse_on() ? "mouse on" : "mouse off (keyboard only)");
        break;
    case OPT_ASCII:
        glyphs_init(glyphs_ascii() ? CONFIG_OFF : CONFIG_ON);
        ui_invalidate();
        break;
    default:
        break;
    }
    return UI_REQ_NONE;
}
