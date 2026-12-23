/*
 * ui.c - glue between the snapshot and the panels: the shared state,
 * configuration, focus, the frame buffer, process actions and key
 * dispatch. The rest of the user interface lives in ui_*.c (batch output,
 * drawing helpers, menus, help, guard dialogs, process detail, line
 * editing, mouse, saving and profiles), sharing ui_internal.h.
 *
 * Keys come from the table in keys.c: the dispatcher, the help window and
 * the bottom bar are all built from it.
 */
#define _GNU_SOURCE

#include "ui_internal.h"

term_buf_t g_out;              /* one frame, reused; grows as needed */
int g_batch;
int g_cols = 80, g_rows = 24;
static int g_full = 1;         /* next frame clears the whole screen */
int g_focus = -1;              /* focused panel index                */
const snapshot_t *g_last; /* last snapshot seen, for layout    */

int g_paused;
char g_msg[256];
double g_msg_time = -100.0;
double g_delay_shown = 2.0;

/* A signal waiting for y/N: to one process, or to every mark (multi). */
struct ui_confirm g_confirm;

int g_tree;                     /* tree view (t) */
int g_threads;                  /* one row per thread (H) */
static int g_single;            /* actions ignore the marks (detail) */
int g_detail_prev = -1;         /* focus before the detail overlay opened */

/* followed process (f) */
static struct {
    int pid;                    /* -1 = none */
    unsigned long long starttime;
    char comm[64];
} g_follow = { -1, 0, "" };

int g_mode;

/* the line being edited (the / filter, a rule, a ttl): UTF-8 bytes,
 * cursor as a byte offset, at most g_ecap - 1 bytes */
char g_edit[GUARD_TEXT_MAX];
int g_elen, g_ecur, g_ecap = VIEW_TEXT_MAX;

/* Input dropped until the next frame is written (see ui_handle_key()). */
static int g_hold;

struct ui_form g_form;

struct ui_ask g_ask;

double g_guard_ttl = GUARD_TTL_DEFAULT;
int g_child_pid, g_child_running;

struct ui_menu g_menu;

/* profile names of the open profile menu (p) */
char g_pnames[PROFILE_LIST_MAX][PROFILE_NAME_MAX];

/* help window */
int g_help_scroll, g_help_rows, g_help_total;

/* phase 7: the config file, the settings as loaded (what W compares
 * against) and a border being dragged with the mouse */
char g_cfg_file[512];           /* --config FILE, "" = default location */

char g_base[SK_COUNT][512];
/* color.<role> as loaded / last saved: the override spec, "" = none */
char g_color_base[ROLE_COUNT][64];
int g_drag_node = -1;

/* 1.1: profiles. The configuration last applied (a failed switch goes
 * back to it), the profile mtop started with (what W compares against
 * for the "profile" key of mtoprc), and the command-line settings that
 * describe the terminal (--colors, --ascii, --no-mouse): a switch keeps
 * them, everything else of the look comes from the profile. */
config_t g_applied;
char g_base_profile[PROFILE_NAME_MAX];

struct ui_cli_keep g_cli_keep[CLI_KEEP_MAX];
int g_ncli_keep;
double *g_delayp;               /* the loop's delay, during a key        */

void color_value(int role, char *buf, size_t n)
{
    if (theme_role_custom(role))
        theme_role_spec(role, buf, n);
    else if (n)
        buf[0] = '\0';
}

hit_t g_hits[MAX_HITS];
int g_nhits;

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
int act_marks(void)
{
    return g_single ? 0 : marks_count();
}

/* "SIGTERM", or "signal 34" for one the table does not name. */
const char *sig_label(int sig, char *buf, size_t n)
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
void send_signal(int sig, int multi, int pid,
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

void ask_signal(int sig, int multi, const proc_t *q)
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


int focusable(int i)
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
int apply_look(const config_t *cfg, int batch, int live,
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
void reset_base(void)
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
rect_t layout_area(void)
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

void refilter(const snapshot_t *s)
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

int panel_key(const snapshot_t *s, int key)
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

void set_delay(double *delay, double d)
{
    if (d > 30.0)
        d = 30.0;
    if (d < 0.5)
        d = 0.5;
    *delay = d;
    g_delay_shown = d;
    ui_message("delay %.1fs", d);
}

int list_action(const snapshot_t *s, const keybind_t *b, int key,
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
