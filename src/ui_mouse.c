/*
 * ui_mouse.c - mouse: clicks on the bottom bar, dragging panel borders,
 * and dispatch of clicks and the wheel.
 *
 * Part of the user interface split out of ui.c; what the ui_*.c files
 * share is declared in ui_internal.h.
 */
#define _GNU_SOURCE

#include "ui_internal.h"

#define WHEEL_ROWS    3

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

int handle_mouse(const snapshot_t *s, const term_mouse_t *m,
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
