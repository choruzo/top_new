/*
 * panel_procs.c - the process list: column header, rows, selection,
 * scrolling, movement keys, process actions (marks, signals, renice,
 * follow, watch, new guard rule), tree collapse and the mouse (click,
 * double click for the detail, wheel, header click to sort). It shows the filtered view (view.h), or in tree
 * view the tree order over it (tree.h), not every process of the snapshot.
 *
 * Rows are addressed through procs_rows() / procs_row(), so the flat list
 * and the tree share every piece of selection and scrolling logic. The
 * selection is a pid and survives re-sorts, filters and tree rebuilds.
 */
#include <stdio.h>
#include <string.h>

#include "glyphs.h"
#include "layout.h"
#include "marks.h"
#include "panel.h"
#include "term.h"
#include "theme.h"
#include "tree.h"
#include "ui.h"
#include "util.h"
#include "view.h"
#include "watch.h"

#define WHEEL_ROWS      3

/* ------------------------------------------------------------------ */
/* rows: the flat view or the tree order                               */
/* ------------------------------------------------------------------ */

size_t procs_rows(void)
{
    return ui_tree_mode() ? tree_count() : view_count();
}

const proc_t *procs_row(const snapshot_t *s, size_t i)
{
    if (ui_tree_mode()) {
        const tree_row_t *r = tree_row(i);

        return r ? view_get(s, r->vidx) : NULL;
    }
    return view_get(s, i);
}

int procs_row_of(const snapshot_t *s, int pid)
{
    if (pid <= 0)
        return -1;
    return ui_tree_mode() ? tree_find_pid(s, pid) : view_find_pid(s, pid);
}

static void append(char *buf, size_t n, size_t *len, const char *t)
{
    size_t k = strlen(t);

    if (*len + k + 1 > n)
        return;
    memcpy(buf + *len, t, k + 1);
    *len += k;
}

const char *procs_tree_prefix(size_t i, int maxw, char *buf, size_t n)
{
    const tree_row_t *r;
    size_t len = 0;
    int d, depth, first = 0;

    buf[0] = '\0';
    if (!ui_tree_mode() || !(r = tree_row(i)))
        return buf;
    depth = r->depth > TREE_DEPTH_MAX ? TREE_DEPTH_MAX : r->depth;
    if (depth == 0) {
        if (r->collapsed && r->has_kids)
            append(buf, n, &len, glyph_tree_fold());
        return buf;
    }
    if (maxw > 0 && depth * 3 > maxw)
        first = depth - (maxw / 3 > 1 ? maxw / 3 : 1);
    for (d = first; d < depth - 1; d++)
        append(buf, n, &len, glyph_tree((r->cont >> d) & 1ULL ? TREE_VERT
                                                               : TREE_GAP, 0));
    append(buf, n, &len, glyph_tree(r->last ? TREE_ELL : TREE_TEE,
                                    r->collapsed && r->has_kids));
    return buf;
}

/* ------------------------------------------------------------------ */
/* selection                                                           */
/* ------------------------------------------------------------------ */

static int sel_index(const panel_t *p, const snapshot_t *s)
{
    return procs_row_of(s, p->sel_pid);
}

static const proc_t *sel_proc(const panel_t *p, const snapshot_t *s)
{
    int idx = sel_index(p, s);

    return idx >= 0 ? procs_row(s, (size_t)idx) : NULL;
}

/*
 * Keep the selected pid if it is still shown, else the first row. A
 * followed process takes the selection back whenever it is shown.
 */
static void procs_refreshed(panel_t *p, const snapshot_t *s)
{
    const proc_t *first = procs_row(s, 0);
    int fp = ui_follow_pid();

    if (fp > 0 && procs_row_of(s, fp) >= 0)
        p->sel_pid = fp;
    else if (!first)
        p->sel_pid = -1;
    else if (sel_index(p, s) < 0)
        p->sel_pid = first->pid;
}

/* Mark / watch column on the left: only while something is marked or
 * watched, so the normal list keeps every cell for data. */
static int want_gutter(void)
{
    return marks_count() > 0 || watch_count() > 0;
}

static int max_scroll(const panel_t *p)
{
    int n = (int)procs_rows(), rows = p->page;

    return n > rows ? n - rows : 0;
}

/* Keep the selection visible, moving the scroll offset as little as
 * possible. */
static void fix_scroll(panel_t *p, const snapshot_t *s, int nrows)
{
    int idx = sel_index(p, s);
    int n = (int)procs_rows();
    int maxs = n > nrows ? n - nrows : 0;

    if (idx >= 0 && nrows > 0) {
        if (idx < p->scroll)
            p->scroll = idx;
        if (idx >= p->scroll + nrows)
            p->scroll = idx - nrows + 1;
    }
    if (p->scroll > maxs)
        p->scroll = maxs;
    if (p->scroll < 0)
        p->scroll = 0;
}

static unsigned procs_needs(panel_t *p)
{
    unsigned need = 0;
    int vis[COL_MAX];

    /* before the first layout every configured column counts */
    if (p->rect.w <= 0)
        return columns_need_all();
    columns_fit(p->rect.w - want_gutter(), vis, COL_MAX, &need);
    return need;
}

/* Text of one cell, aligned inside [x, x+w). Clips on the right. */
static void put_cell(int x, int y, int w, int align, const char *text,
                     style_t st)
{
    int tw = cv_text_width(text);

    if (align == ALIGN_RIGHT && tw < w)
        x += w - tw;
    cv_text(x, y, w, text, st);
}

static void procs_draw(panel_t *p, const snapshot_t *s, rect_t r, int focused)
{
    int *xs = p->colx, *ws = p->colw;
    const column_t *sortc = columns_sort_col();
    unsigned need;
    int i, k, x, nrows;
    style_t hdr = theme_style(ROLE_COL_HEADER);

    rect_t full = r;

    p->hdr_y = -1;
    p->gutter = want_gutter();
    if (r.h <= 0 || r.w <= p->gutter)
        return;
    r.x += p->gutter;
    r.w -= p->gutter;
    p->nvis = columns_fit(r.w, p->vis, COL_MAX, &need);

    /* column positions; the flexible column takes the rest */
    x = r.x;
    for (k = 0; k < p->nvis; k++) {
        const column_t *c = columns_get(p->vis[k]);
        int w = c->width;

        if (w == 0) {
            int rest = 0, j;
            for (j = k + 1; j < p->nvis; j++)
                rest += 1 + columns_get(p->vis[j])->width;
            w = r.x + r.w - x - rest;
            if (w < 1)
                w = 1;
        }
        xs[k] = x;
        ws[k] = w;
        x += w + 1;
    }

    /* header row */
    p->hdr_y = r.y;
    cv_fill((rect_t){ full.x, r.y, full.w, 1 }, ' ', hdr);
    for (k = 0; k < p->nvis; k++) {
        const column_t *c = columns_get(p->vis[k]);
        char t[48];

        if (c == sortc) {
            const char *arrow = columns_sort_desc() ? glyph_arrow_down()
                                                    : glyph_arrow_up();
            if (c->align == ALIGN_RIGHT)
                snprintf(t, sizeof t, "%s%s", arrow, c->title);
            else
                snprintf(t, sizeof t, "%s%s", c->title, arrow);
            if (cv_text_width(t) > ws[k])
                snprintf(t, sizeof t, "%s", c->title);
            cv_fill((rect_t){ xs[k], r.y, ws[k], 1 }, ' ',
                    theme_style(ROLE_COL_SORTED));
            put_cell(xs[k], r.y, ws[k], c->align, t,
                     theme_style(ROLE_COL_SORTED));
        } else {
            put_cell(xs[k], r.y, ws[k], c->align, c->title, hdr);
        }
    }

    nrows = r.h - 1;
    p->page = nrows > 1 ? nrows : 1;
    fix_scroll(p, s, nrows);

    if (procs_rows() == 0 && nrows > 0) {
        const char *msg = view_filtered() ? "no matching processes"
                                          : "no processes";
        int w = cv_text_width(msg);

        cv_text(r.x + (w < r.w ? (r.w - w) / 2 : 0), r.y + 1 + (nrows - 1) / 2,
                r.w, msg, theme_style(ROLE_DIM));
        return;
    }

    for (i = 0; i < nrows; i++) {
        int idx = p->scroll + i, y = r.y + 1 + i;
        const proc_t *q = procs_row(s, (size_t)idx);
        int marked, watched;

        if (!q)
            break;
        marked = marks_has(q->pid, q->starttime);
        watched = p->gutter && watch_contains(q->pid);
        for (k = 0; k < p->nvis; k++) {
            const column_t *c = columns_get(p->vis[k]);
            /* a command line can be long; only the visible part matters */
            char buf[512];
            int role = column_cell(c, q, buf, sizeof buf);
            int x = xs[k], w = ws[k];

            if (ui_tree_mode() && strcmp(c->id, "command") == 0) {
                char pre[TREE_DEPTH_MAX * 9 + 8];
                int pw;

                /* deep trees keep at least half the cell for the name */
                procs_tree_prefix((size_t)idx, w / 2, pre, sizeof pre);
                pw = cv_text(x, y, w, pre, theme_style(ROLE_TREE));
                x += pw;
                w -= pw;
                if (w <= 0)
                    continue;
            }
            put_cell(x, y, w, c->align, buf, theme_style(role));
        }
        if (marked)
            cv_restyle((rect_t){ r.x, y, r.w, 1 }, theme_style(ROLE_MARK));
        if (p->gutter && (marked || watched))
            cv_text(full.x, y, 1, marked ? glyph_mark() : glyph_watch(),
                    theme_style(marked ? ROLE_MARK : ROLE_WATCHED));
        if (q->pid == p->sel_pid)
            cv_restyle((rect_t){ full.x, y, full.w, 1 },
                       theme_style(focused ? ROLE_SELECTION
                                           : ROLE_SELECTION_DIM));
    }
}

static void procs_info(panel_t *p, const snapshot_t *s, char *buf, size_t n)
{
    int idx = sel_index(p, s);
    size_t len = 0;
    uid_t uid;

    buf[0] = '\0';
    if (view_text()[0])
        len += (size_t)snprintf(buf + len, n - len, "filter: %s  ", view_text());
    if (len < n && view_user(&uid))
        len += (size_t)snprintf(buf + len, n - len, "user: %s  ", user_of(uid));
    if (len < n && view_hide_kthreads())
        len += (size_t)snprintf(buf + len, n - len, "no kthreads  ");
    if (len < n && view_cgroup()[0])
        len += (size_t)snprintf(buf + len, n - len, "cgroup: %s  ",
                                view_cgroup());
    if (len < n && view_only_watched())
        len += (size_t)snprintf(buf + len, n - len, "watched only  ");
    if (len < n && ui_tree_mode())
        len += (size_t)snprintf(buf + len, n - len, "tree  ");
    if (len < n && ui_follow_pid() > 0)
        len += (size_t)snprintf(buf + len, n - len, "follow %d%s  ",
                                ui_follow_pid(),
                                procs_row_of(s, ui_follow_pid()) < 0
                                    ? " (hidden)" : "");
    if (len < n && marks_count() > 0)
        len += (size_t)snprintf(buf + len, n - len, "%d marked  ",
                                marks_count());
    if (len >= n)
        return;
    if (view_filtered())
        snprintf(buf + len, n - len, "(%zu/%zu)", procs_rows(), s->nprocs);
    else if (idx >= 0)
        snprintf(buf + len, n - len, "%d/%zu", idx + 1, s->nprocs);
    else
        snprintf(buf + len, n - len, "%zu", s->nprocs);
}

/* Select row idx (clamped). Moving away from a followed process by hand
 * stops following it. */
static void select_index(panel_t *p, const snapshot_t *s, int idx)
{
    int n = (int)procs_rows();
    const proc_t *q;

    if (n == 0)
        return;
    if (idx < 0)
        idx = 0;
    if (idx >= n)
        idx = n - 1;
    q = procs_row(s, (size_t)idx);
    if (!q)
        return;
    p->sel_pid = q->pid;
    if (ui_follow_pid() > 0 && q->pid != ui_follow_pid())
        ui_follow_release("follow stopped (selection moved)");
}

static void move_selection(panel_t *p, const snapshot_t *s, int delta)
{
    int idx = sel_index(p, s);

    if (idx < 0)
        return;
    select_index(p, s, idx + delta);
}

static void toggle_mark(panel_t *p, const snapshot_t *s)
{
    const proc_t *q = sel_proc(p, s);

    if (!q)
        return;
    if (marks_toggle(q->pid, q->starttime) < 0) {
        ui_message("at most %d processes can be marked", MARKS_MAX);
        return;
    }
    move_selection(p, s, 1);
}

/* w with marks: watch every marked process, or unwatch them all when
 * every one is already watched. */
static void watch_marked(const snapshot_t *s)
{
    int n = marks_count(), i, all = 1, added = 0, full = 0;

    for (i = 0; i < n; i++)
        if (!watch_contains(marks_get(i)->pid))
            all = 0;
    for (i = 0; i < n; i++) {
        const mark_t *m = marks_get(i);

        if (all) {
            watch_remove(m->pid);
        } else if (!watch_contains(m->pid)) {
            const proc_t *q = snap_find(s, m->pid, m->starttime, 0);
            int r = watch_add(m->pid, m->starttime, q ? q->comm : NULL);

            if (r == 0)
                added++;
            else if (r < 0)
                full++;
        }
    }
    if (all)
        ui_message("stopped watching the %d marked process%s", n,
                   n == 1 ? "" : "es");
    else if (full)
        ui_message("watching %d more marked process%s; the watch list is "
                   "full (%d)", added, added == 1 ? "" : "es", WATCH_MAX);
    else
        ui_message("watching %d more marked process%s%s", added,
                   added == 1 ? "" : "es",
                   layout_shows_watch() ? ""
                   : "; add the 'watch' panel to the layout to see them");
}

static void toggle_watch(const snapshot_t *s, const proc_t *q)
{
    if (marks_count() > 0) {
        watch_marked(s);
        return;
    }
    if (!q)
        return;
    if (watch_contains(q->pid)) {
        watch_remove(q->pid);
        ui_message("stopped watching %d (%s)", q->pid, q->comm);
        return;
    }
    switch (watch_add(q->pid, q->starttime, q->comm)) {
    case 0:
        if (layout_shows_watch())
            ui_message("watching %d (%s)", q->pid, q->comm);
        else
            ui_message("watching %d (%s); add the 'watch' panel to the "
                       "layout to see its history", q->pid, q->comm);
        break;
    case 1:
        break;
    default:
        ui_message("the watch list is full (%d processes)", WATCH_MAX);
        break;
    }
}

/*
 * Left: collapse an open node, else go to the parent. Right: expand a
 * collapsed node, else go to the first child.
 */
static int tree_key(panel_t *p, const snapshot_t *s, int key)
{
    int idx = sel_index(p, s);
    const tree_row_t *r = idx >= 0 ? tree_row((size_t)idx) : NULL;
    const proc_t *q = idx >= 0 ? procs_row(s, (size_t)idx) : NULL;

    if (!ui_tree_mode()) {
        ui_message("Left / Right collapse and expand in the tree view (t)");
        return UI_REQ_NONE;
    }
    if (!r || !q)
        return UI_REQ_NONE;
    if (key == KEY_LEFT) {
        if (r->has_kids && !r->collapsed) {
            tree_set_collapsed(q->pid, q->starttime, 1);
            return UI_REQ_RESORT;
        }
        if (r->depth > 0) {
            int pi = procs_row_of(s, q->ppid);

            if (pi >= 0)
                select_index(p, s, pi);
        }
        return UI_REQ_NONE;
    }
    if (r->has_kids && r->collapsed) {
        tree_set_collapsed(q->pid, q->starttime, 0);
        return UI_REQ_RESORT;
    }
    if (r->has_kids)
        move_selection(p, s, 1);
    return UI_REQ_NONE;
}

static int procs_key(panel_t *p, const snapshot_t *s, int key)
{
    int page = p->page > 0 ? p->page : 10;

    switch (key) {
    case 'j': case KEY_DOWN:
        move_selection(p, s, 1);
        return UI_REQ_NONE;
    case 'k': case KEY_UP:
        move_selection(p, s, -1);
        return UI_REQ_NONE;
    case KEY_PGDN:
        move_selection(p, s, page);
        return UI_REQ_NONE;
    case KEY_PGUP:
        move_selection(p, s, -page);
        return UI_REQ_NONE;
    case 'g': case KEY_HOME:
        select_index(p, s, 0);
        return UI_REQ_NONE;
    case 'G': case KEY_END:
        select_index(p, s, (int)procs_rows() - 1);
        return UI_REQ_NONE;
    case ' ':
        toggle_mark(p, s);
        return UI_REQ_NONE;
    case 'x':
        ui_ask_kill(sel_proc(p, s));
        return UI_REQ_NONE;
    case KEY_F(9):
        ui_signal_menu(sel_proc(p, s));
        return UI_REQ_NONE;
    case '[':
        return ui_renice(s, sel_proc(p, s), -1);
    case ']':
        return ui_renice(s, sel_proc(p, s), 1);
    case 'f':
        ui_follow(sel_proc(p, s));
        return UI_REQ_NONE;
    case 'w':
        toggle_watch(s, sel_proc(p, s));
        return UI_REQ_NONE;
    case 'R':
        if (!sel_proc(p, s)) {
            ui_message("no process selected (a types a rule by hand)");
            return UI_REQ_NONE;
        }
        ui_rule_form(sel_proc(p, s));
        return UI_REQ_NONE;
    case KEY_LEFT: case KEY_RIGHT:
        return tree_key(p, s, key);
    default:
        return -1;
    }
}

/*
 * Wheel: scroll the rows and move the selection by the same amount, so the
 * selected row keeps its place on screen; at either end only the selection
 * moves.
 */
static void wheel(panel_t *p, const snapshot_t *s, int delta)
{
    int old = p->scroll, idx = sel_index(p, s), moved;

    p->scroll += delta;
    if (p->scroll > max_scroll(p))
        p->scroll = max_scroll(p);
    if (p->scroll < 0)
        p->scroll = 0;
    moved = p->scroll - old;
    if (idx < 0)
        return;
    select_index(p, s, idx + (moved ? moved : delta));
}

static int procs_mouse(panel_t *p, const snapshot_t *s, const term_mouse_t *m)
{
    static double last_t;
    static int last_pid = -1;
    int k, row;

    if (p->folded)
        return UI_REQ_NONE;
    if (m->button == MOUSE_WHEEL_UP || m->button == MOUSE_WHEEL_DOWN) {
        wheel(p, s, m->button == MOUSE_WHEEL_UP ? -WHEEL_ROWS : WHEEL_ROWS);
        return UI_REQ_NONE;
    }
    if (m->button != MOUSE_LEFT || !m->press || p->hdr_y < 0 || p->folded)
        return UI_REQ_NONE;

    if (m->y == p->hdr_y) {             /* header: sort, again = invert */
        for (k = 0; k < p->nvis; k++)
            if (m->x >= p->colx[k] && m->x < p->colx[k] + p->colw[k]) {
                const column_t *c = columns_get(p->vis[k]);

                if (c == columns_sort_col())
                    columns_sort_toggle();
                else
                    columns_sort_by_id(c->id);
                ui_message("sort: %s %s", columns_sort_col()->title,
                           columns_sort_desc() ? "descending" : "ascending");
                return UI_REQ_RESORT;
            }
        return UI_REQ_NONE;
    }

    row = m->y - p->hdr_y - 1;
    if (row < 0 || row >= p->page)
        return UI_REQ_NONE;
    {
        const proc_t *q = procs_row(s, (size_t)(p->scroll + row));
        double now = mono();

        if (!q)
            return UI_REQ_NONE;
        if (p->gutter && m->x == p->rect.x) {   /* mark column */
            if (marks_toggle(q->pid, q->starttime) < 0)
                ui_message("at most %d processes can be marked", MARKS_MAX);
            return UI_REQ_NONE;
        }
        select_index(p, s, p->scroll + row);
        if (q->pid == last_pid && now - last_t < DOUBLE_CLICK_S) {
            last_pid = -1;              /* a third click starts over */
            ui_detail_open(s, q);
        } else {
            last_pid = q->pid;
            last_t = now;
        }
    }
    return UI_REQ_NONE;
}

static const char *procs_title(panel_t *p)
{
    (void)p;
    return ui_threads_mode() ? "Threads" : NULL;
}

const panel_ops_t PANEL_PROCS = {
    "procs", "Processes", 1, 1, 30, 3,
    NULL, procs_needs, procs_draw, procs_info, procs_key, procs_refreshed,
    procs_mouse, procs_title,
};
