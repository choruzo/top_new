/*
 * panel_procs.c - the process list: column header, rows, selection,
 * scrolling and the v0.2 keys (sort, move, kill).
 */
#include <stdio.h>
#include <string.h>

#include "glyphs.h"
#include "panel.h"
#include "term.h"
#include "theme.h"
#include "ui.h"

static int sel_index(const panel_t *p, const snapshot_t *s)
{
    size_t i;

    for (i = 0; i < s->nprocs; i++)
        if (s->procs[i].pid == p->sel_pid)
            return (int)i;
    return -1;
}

static void procs_refreshed(panel_t *p, const snapshot_t *s)
{
    if (s->nprocs == 0)
        p->sel_pid = -1;
    else if (sel_index(p, s) < 0)
        p->sel_pid = s->procs[0].pid;
}

/* Keep the selection visible, moving the scroll offset as little as
 * possible. */
static void fix_scroll(panel_t *p, const snapshot_t *s, int nrows)
{
    int idx = sel_index(p, s);
    int max_scroll = (int)s->nprocs > nrows ? (int)s->nprocs - nrows : 0;

    if (idx >= 0 && nrows > 0) {
        if (idx < p->scroll)
            p->scroll = idx;
        if (idx >= p->scroll + nrows)
            p->scroll = idx - nrows + 1;
    }
    if (p->scroll > max_scroll)
        p->scroll = max_scroll;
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
    int xs[COL_MAX], ws[COL_MAX];
    const column_t *sortc = columns_sort_col();
    unsigned need;
    int i, k, x, nrows;
    style_t hdr = theme_style(ROLE_COL_HEADER);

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

    for (i = 0; i < nrows; i++) {
        int idx = p->scroll + i, y = r.y + 1 + i;
        const proc_t *q;

        if (idx >= (int)s->nprocs)
            break;
        q = &s->procs[idx];
        for (k = 0; k < p->nvis; k++) {
            const column_t *c = columns_get(p->vis[k]);
            char buf[128];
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

    if (idx >= 0)
        snprintf(buf, n, "%d/%zu", idx + 1, s->nprocs);
    else
        snprintf(buf, n, "%zu", s->nprocs);
}

static void move_selection(panel_t *p, const snapshot_t *s, int delta)
{
    int idx = sel_index(p, s);

    if (idx < 0)
        return;
    idx += delta;
    if (idx < 0)
        idx = 0;
    if (idx >= (int)s->nprocs)
        idx = (int)s->nprocs - 1;
    p->sel_pid = s->procs[idx].pid;
}

static int sort_by(const char *id)
{
    columns_sort_by_id(id);
    ui_message("sort: %s %s", columns_sort_col()->title,
               columns_sort_desc() ? "descending" : "ascending");
    return UI_REQ_RESORT;
}

static int procs_key(panel_t *p, const snapshot_t *s, int key)
{
    int page = p->page > 0 ? p->page : 10;

    switch (key) {
    case 'P': return sort_by("cpu");
    case 'M': return sort_by("mem");
    case 'T': return sort_by("time");
    case 'N': return sort_by("pid");
    case '<': case ',':
        columns_sort_step(-1);
        return sort_by(columns_sort_col()->id);
    case '>': case '.':
        columns_sort_step(1);
        return sort_by(columns_sort_col()->id);
    case 'I':
        columns_sort_toggle();
        ui_message("sort: %s %s", columns_sort_col()->title,
                   columns_sort_desc() ? "descending" : "ascending");
        return UI_REQ_RESORT;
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
        if (s->nprocs)
            p->sel_pid = s->procs[0].pid;
        return UI_REQ_NONE;
    case 'G': case KEY_END:
        if (s->nprocs)
            p->sel_pid = s->procs[s->nprocs - 1].pid;
        return UI_REQ_NONE;
    case 'x':
        {
            int idx = sel_index(p, s);
            if (idx >= 0)
                ui_ask_kill(s->procs[idx].pid, s->procs[idx].starttime,
                            s->procs[idx].comm);
        }
        return UI_REQ_NONE;
    default:
        return -1;
    }
}

const panel_ops_t PANEL_PROCS = {
    "procs", "Processes", 1, 1, 30, 3,
    NULL, procs_needs, procs_draw, procs_info, procs_key, procs_refreshed,
};
