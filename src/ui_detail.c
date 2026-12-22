/*
 * ui_detail.c - the process detail overlay and the thread view toggle.
 *
 * Part of the user interface split out of ui.c; what the ui_*.c files
 * share is declared in ui_internal.h.
 */
#define _GNU_SOURCE

#include "ui_internal.h"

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
void detail_from_focus(const snapshot_t *s)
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
void sel_threads_to_procs(const snapshot_t *s)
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

int toggle_threads(const snapshot_t *s)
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
