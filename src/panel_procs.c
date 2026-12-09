/*
 * panel_procs.c - the process list: column header, rows, selection,
 * scrolling, movement keys, kill and the mouse (click, double click, wheel,
 * header click to sort). It shows the filtered view (view.h), not every
 * process of the snapshot.
 */
#include <stdio.h>
#include <string.h>

#include "glyphs.h"
#include "panel.h"
#include "term.h"
#include "theme.h"
#include "ui.h"
#include "util.h"
#include "view.h"

#define WHEEL_ROWS      3
#define DOUBLE_CLICK_S  0.400

static int sel_index(const panel_t *p, const snapshot_t *s)
{
    return view_find_pid(s, p->sel_pid);
}

/* Keep the selected pid if it is still in the view, else the first row. */
static void procs_refreshed(panel_t *p, const snapshot_t *s)
{
    const proc_t *first = view_get(s, 0);

    if (!first)
        p->sel_pid = -1;
    else if (sel_index(p, s) < 0)
        p->sel_pid = first->pid;
}

static int max_scroll(const panel_t *p)
{
    int n = (int)view_count(), rows = p->page;

    return n > rows ? n - rows : 0;
}

/* Keep the selection visible, moving the scroll offset as little as
 * possible. */
static void fix_scroll(panel_t *p, const snapshot_t *s, int nrows)
{
    int idx = sel_index(p, s);
    int n = (int)view_count();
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
    columns_fit(p->rect.w, vis, COL_MAX, &need);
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

    p->hdr_y = -1;
    if (r.h <= 0 || r.w <= 0)
        return;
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
    cv_fill((rect_t){ r.x, r.y, r.w, 1 }, ' ', hdr);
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

    if (view_count() == 0 && nrows > 0) {
        const char *msg = view_filtered() ? "no matching processes"
                                          : "no processes";
        int w = cv_text_width(msg);

        cv_text(r.x + (w < r.w ? (r.w - w) / 2 : 0), r.y + 1 + (nrows - 1) / 2,
                r.w, msg, theme_style(ROLE_DIM));
        return;
    }

    for (i = 0; i < nrows; i++) {
        int idx = p->scroll + i, y = r.y + 1 + i;
        const proc_t *q = view_get(s, (size_t)idx);

        if (!q)
            break;
        for (k = 0; k < p->nvis; k++) {
            const column_t *c = columns_get(p->vis[k]);
            /* a command line can be long; only the visible part matters */
            char buf[512];
            int role = column_cell(c, q, buf, sizeof buf);

            put_cell(xs[k], y, ws[k], c->align, buf, theme_style(role));
        }
        if (q->pid == p->sel_pid)
            cv_restyle((rect_t){ r.x, y, r.w, 1 },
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
    if (len >= n)
        return;
    if (view_filtered())
        snprintf(buf + len, n - len, "(%zu/%zu)", view_count(), s->nprocs);
    else if (idx >= 0)
        snprintf(buf + len, n - len, "%d/%zu", idx + 1, s->nprocs);
    else
        snprintf(buf + len, n - len, "%zu", s->nprocs);
}

static void select_index(panel_t *p, const snapshot_t *s, int idx)
{
    int n = (int)view_count();

    if (n == 0)
        return;
    if (idx < 0)
        idx = 0;
    if (idx >= n)
        idx = n - 1;
    p->sel_pid = view_get(s, (size_t)idx)->pid;
}

static void move_selection(panel_t *p, const snapshot_t *s, int delta)
{
    int idx = sel_index(p, s);

    if (idx < 0)
        return;
    select_index(p, s, idx + delta);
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
        select_index(p, s, (int)view_count() - 1);
        return UI_REQ_NONE;
    case 'x':
        {
            int idx = sel_index(p, s);
            const proc_t *q = idx >= 0 ? view_get(s, (size_t)idx) : NULL;

            if (q)
                ui_ask_kill(q->pid, q->starttime, q->comm);
        }
        return UI_REQ_NONE;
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
        const proc_t *q = view_get(s, (size_t)(p->scroll + row));
        double now = mono();

        if (!q)
            return UI_REQ_NONE;
        p->sel_pid = q->pid;
        if (q->pid == last_pid && now - last_t < DOUBLE_CLICK_S) {
            ui_message("detail: phase 5 (pid %d)", q->pid);
            last_pid = -1;              /* a third click starts over */
        } else {
            last_pid = q->pid;
            last_t = now;
        }
    }
    return UI_REQ_NONE;
}

const panel_ops_t PANEL_PROCS = {
    "procs", "Processes", 1, 1, 30, 3,
    NULL, procs_needs, procs_draw, procs_info, procs_key, procs_refreshed,
    procs_mouse,
};
