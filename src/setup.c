/*
 * setup.c - the setup screen (see setup.h).
 *
 * The pane is drawn into the canvas like everything else: tabs on the
 * first row, the tab's list, then a short legend. Nothing is allocated:
 * the lists are rebuilt into fixed arrays when drawn or when a key needs
 * them (the layout outline has at most 2 * LAYOUT_MAX_PANELS nodes).
 */
#include "setup.h"

#include <stdio.h>
#include <string.h>

#include "columns.h"
#include "glyphs.h"
#include "keys.h"
#include "layout.h"
#include "panel.h"
#include "sysstats.h"
#include "theme.h"
#include "ui.h"

enum { TAB_LAYOUT, TAB_COLUMNS, TAB_COLORS, TAB_GENERAL, NTABS };
static const char *const TAB_NAMES[NTABS] = {
    "Layout", "Columns", "Colors", "General"
};

/* the choosers inside the Layout tab, and the size field */
enum { SUB_NONE, SUB_KIND, SUB_METRIC, SUB_PRESET, SUB_SIZE };
enum { OP_SPLIT_H, OP_SPLIT_V, OP_REPLACE };

#define ITEMS_MAX (2 * LAYOUT_MAX_PANELS)
#define CHOICES_MAX 48

static int g_open;
static int g_tab;
static int g_sel[NTABS], g_scroll[NTABS];
static int g_role_scroll;           /* Colors: first role shown */

static int g_sub, g_op;
static char g_choice[CHOICES_MAX][24];
static int g_nchoice, g_csel, g_cscroll;
static char g_size[16];
static int g_size_len;

/* geometry of the last draw, for the mouse */
static rect_t g_pane;
static int g_tab_x[NTABS + 1];
static int g_list_y, g_list_h;      /* list rows                          */
static int g_list_first;            /* item shown on the first list row   */

static layout_item_t g_items[ITEMS_MAX];
static int g_nitems;

/* ------------------------------------------------------------------ */

void setup_open(void)
{
    g_open = 1;
    g_sub = SUB_NONE;
}

void setup_close(void)
{
    g_open = 0;
    g_sub = SUB_NONE;
}

int setup_is_open(void)
{
    return g_open;
}

int setup_pane_w(int cols)
{
    int w = cols / 3;

    if (w < SETUP_PANE_MIN)
        w = SETUP_PANE_MIN;
    if (w > 48)
        w = 48;
    if (cols - w - 1 < UI_MIN_COLS)
        return cols;
    return w;
}

int setup_ctx(void)
{
    if (g_sub != SUB_NONE)
        return KCTX_SETUP_LIST;
    return KCTX_SETUP_LAYOUT + g_tab;
}

static void load_items(void)
{
    g_nitems = layout_items(g_items, ITEMS_MAX);
    if (g_sel[TAB_LAYOUT] >= g_nitems)
        g_sel[TAB_LAYOUT] = g_nitems - 1;
    if (g_sel[TAB_LAYOUT] < 0)
        g_sel[TAB_LAYOUT] = 0;
}

static int sel_node(void)
{
    load_items();
    return g_nitems > 0 ? g_items[g_sel[TAB_LAYOUT]].node : -1;
}

void setup_pick_panel(int panel)
{
    int node = layout_node_of_panel(panel), i;

    load_items();
    for (i = 0; i < g_nitems; i++)
        if (g_items[i].node == node)
            g_sel[TAB_LAYOUT] = i;
}

/* ------------------------------------------------------------------ */
/* lists                                                               */
/* ------------------------------------------------------------------ */

/* Columns tab: the active columns in order, then the others. */
static int column_order(const column_t **out, int max)
{
    int n = 0, i;

    for (i = 0; i < columns_count() && n < max; i++)
        out[n++] = columns_get(i);
    for (i = 0; i < columns_table_count() && n < max; i++)
        if (columns_active_pos(columns_table_get(i)) < 0)
            out[n++] = columns_table_get(i);
    return n;
}

static int list_len(int tab)
{
    switch (tab) {
    case TAB_LAYOUT:  load_items(); return g_nitems;
    case TAB_COLUMNS: return columns_table_count();
    case TAB_COLORS:  return theme_count();
    default:          return OPT_COUNT;
    }
}

static void move_sel(int delta)
{
    int n = g_sub != SUB_NONE ? g_nchoice : list_len(g_tab);
    int *sel = g_sub != SUB_NONE ? &g_csel : &g_sel[g_tab];

    *sel += delta;
    if (*sel >= n)
        *sel = n - 1;
    if (*sel < 0)
        *sel = 0;
}

static void choices_add(const char *s)
{
    if (g_nchoice < CHOICES_MAX)
        snprintf(g_choice[g_nchoice++], sizeof g_choice[0], "%s", s);
}

static void open_kind(int op)
{
    const char *p = panel_names();

    g_nchoice = 0;
    while (*p) {
        char w[24];
        size_t n = 0;

        while (*p == ' ')
            p++;
        while (*p && *p != ' ' && n + 1 < sizeof w)
            w[n++] = *p++;
        w[n] = '\0';
        if (n)
            choices_add(w);
    }
    choices_add("topmem:watch");
    choices_add("guard:auto");
    g_sub = SUB_KIND;
    g_op = op;
    g_csel = g_cscroll = 0;
}

static void open_metric(void)
{
    int i;

    g_nchoice = 0;
    for (i = 0; i < hist_metrics(); i++) {
        char w[24];

        snprintf(w, sizeof w, "graph:%s", hist_name(i));
        choices_add(w);
    }
    g_sub = SUB_METRIC;
    g_csel = g_cscroll = 0;
}

static void open_preset(void)
{
    const char *p = layout_presets();

    g_nchoice = 0;
    while (*p) {
        char w[24];
        size_t n = 0;

        while (*p == ' ')
            p++;
        while (*p && *p != ' ' && n + 1 < sizeof w)
            w[n++] = *p++;
        w[n] = '\0';
        if (n)
            choices_add(w);
    }
    g_sub = SUB_PRESET;
    g_csel = g_cscroll = 0;
}

static void open_size(void)
{
    int node = sel_node();

    if (layout_node_panel(node) >= 0 || node < 0) {
        ui_message("select a split (vsplit / hsplit) to size it");
        return;
    }
    layout_split_size(node, g_size, sizeof g_size);
    g_size_len = (int)strlen(g_size);
    g_sub = SUB_SIZE;
}

/* ------------------------------------------------------------------ */
/* actions                                                             */
/* ------------------------------------------------------------------ */

static int after_edit(int node, const char *what)
{
    int i;

    ui_layout_edited();
    load_items();
    for (i = 0; i < g_nitems; i++)
        if (g_items[i].node == node)
            g_sel[TAB_LAYOUT] = i;
    ui_message("layout: %s", what);
    return UI_REQ_REFRESH;
}

static int apply_leaf(const char *leaf)
{
    char err[512], what[64];
    int node = sel_node(), r;

    if (g_op == OP_REPLACE)
        r = layout_edit_replace(node, leaf, err, sizeof err);
    else
        r = layout_edit_split(node, g_op == OP_SPLIT_V, leaf, err, sizeof err);
    g_sub = SUB_NONE;
    if (r < 0) {
        /* the parser's message has the text and a caret on more lines */
        char *nl = strchr(err, '\n');

        if (nl)
            *nl = '\0';
        ui_message("%s", err);
        return UI_REQ_NONE;
    }
    snprintf(what, sizeof what, "%s %s", g_op == OP_REPLACE ? "now"
             : "added", leaf);
    return after_edit(r, what);
}

static int choice_accept(void)
{
    char err[512];
    const char *c;

    if (g_csel < 0 || g_csel >= g_nchoice)
        return UI_REQ_NONE;
    c = g_choice[g_csel];
    switch (g_sub) {
    case SUB_KIND:
        if (strcmp(c, "graph") == 0) {
            open_metric();
            return UI_REQ_NONE;
        }
        return apply_leaf(c);
    case SUB_METRIC:
        return apply_leaf(c);
    case SUB_PRESET:
        g_sub = SUB_NONE;
        if (layout_load(c, err, sizeof err) < 0) {
            ui_message("%s", err);
            return UI_REQ_NONE;
        }
        g_sel[TAB_LAYOUT] = 0;
        return after_edit(0, c);
    default:
        return UI_REQ_NONE;
    }
}

static int size_accept(void)
{
    char err[512], sz[16];
    int node = sel_node();

    g_sub = SUB_NONE;
    if (layout_split_set(node, g_size, err, sizeof err) < 0) {
        char *nl = strchr(err, '\n');

        if (nl)
            *nl = '\0';
        ui_message("%s", err);
        return UI_REQ_NONE;
    }
    layout_split_size(node, sz, sizeof sz);
    ui_message("layout: size %s", sz);
    return UI_REQ_NONE;
}

static int layout_action(int action)
{
    char err[512], sz[16];
    int node = sel_node(), r, leaf = layout_node_panel(node) >= 0;

    switch (action) {
    case A_S_SPLIT_H: case A_S_SPLIT_V:
        if (!leaf) {
            ui_message("select a panel to split it");
            break;
        }
        open_kind(action == A_S_SPLIT_V ? OP_SPLIT_V : OP_SPLIT_H);
        break;
    case A_S_KIND:
        if (!leaf) {
            ui_message("select a panel to change its kind");
            break;
        }
        open_kind(OP_REPLACE);
        break;
    case A_S_ENTER:
        if (leaf)
            open_kind(OP_REPLACE);
        else
            open_size();
        break;
    case A_S_REMOVE:
        r = layout_edit_remove(node, err, sizeof err);
        if (r < 0) {
            ui_message("%s", err);
            break;
        }
        return after_edit(r, "removed");
    case A_S_SWAP:
        r = layout_edit_swap(node, err, sizeof err);
        if (r < 0) {
            ui_message("%s", err);
            break;
        }
        return after_edit(r, "sides swapped");
    case A_S_BIGGER: case A_S_SMALLER:
        if (leaf || node < 0) {
            ui_message("select a split to size it (Alt+arrows resize a panel)");
            break;
        }
        if (!layout_split_step(node, action == A_S_BIGGER ? 1 : -1)) {
            ui_message("a guard strip sizes itself");
            break;
        }
        layout_split_size(node, sz, sizeof sz);
        ui_message("layout: size %s", sz);
        break;
    case A_S_SIZE:
        open_size();
        break;
    case A_S_PRESET:
        open_preset();
        break;
    default:
        break;
    }
    return UI_REQ_NONE;
}

static int columns_action(int action)
{
    const column_t *order[64], *c;
    char spec[512], err[256];
    int n = column_order(order, 64), sel = g_sel[TAB_COLUMNS], pos, i;
    size_t len = 0;

    if (sel < 0 || sel >= n)
        return UI_REQ_NONE;
    c = order[sel];
    pos = columns_active_pos(c);
    if (action == A_S_SORT) {
        if (columns_sort_col() == c)
            columns_sort_toggle();
        else
            columns_sort_by_id(c->id);
        ui_message("sort: %s %s", c->title,
                   columns_sort_desc() ? "descending" : "ascending");
        return UI_REQ_RESORT;
    }
    if (action == A_S_TOGGLE) {
        if (pos >= 0 && columns_count() == 1) {
            ui_message("at least one column stays");
            return UI_REQ_NONE;
        }
        if (pos < 0 && columns_count() >= COL_MAX) {
            ui_message("at most %d columns", COL_MAX);
            return UI_REQ_NONE;
        }
        /* the new list: the active ones without c, or with c at the end */
        spec[0] = '\0';
        for (i = 0; i < columns_count(); i++)
            if (columns_get(i) != c)
                len += (size_t)snprintf(spec + len, sizeof spec - len, "%s%s",
                                        len ? " " : "", columns_get(i)->id);
        if (pos < 0)
            snprintf(spec + len, sizeof spec - len, "%s%s", len ? " " : "",
                     c->id);
        if (columns_configure(spec, err, sizeof err) < 0) {
            ui_message("%s", err);
            return UI_REQ_NONE;
        }
        /* follow the column to its new place in the list */
        n = column_order(order, 64);
        for (i = 0; i < n; i++)
            if (order[i] == c)
                g_sel[TAB_COLUMNS] = i;
        ui_message("column %s %s", c->title, pos < 0 ? "shown" : "hidden");
        return UI_REQ_REFRESH;
    }
    if (action == A_S_MOVE_UP || action == A_S_MOVE_DOWN) {
        int to = pos + (action == A_S_MOVE_UP ? -1 : 1);
        const column_t *act[COL_MAX];
        int na = columns_count();

        if (pos < 0) {
            ui_message("only shown columns have a place (Space shows it)");
            return UI_REQ_NONE;
        }
        if (to < 0 || to >= na)
            return UI_REQ_NONE;
        for (i = 0; i < na; i++)
            act[i] = columns_get(i);
        act[pos] = act[to];
        act[to] = c;
        spec[0] = '\0';
        for (i = 0; i < na; i++)
            len += (size_t)snprintf(spec + len, sizeof spec - len, "%s%s",
                                    i ? " " : "", act[i]->id);
        if (columns_configure(spec, err, sizeof err) < 0) {
            ui_message("%s", err);
            return UI_REQ_NONE;
        }
        g_sel[TAB_COLUMNS] = to;
        return UI_REQ_NONE;
    }
    return UI_REQ_NONE;
}

static void set_theme(int i)
{
    if (i < 0 || i >= theme_count())
        return;
    g_sel[TAB_COLORS] = i;
    theme_set(theme_name_at(i));
    ui_message("theme %s%s", theme_name(), theme_overrides()
               ? " (plus the color. lines of mtoprc)" : "");
}

static int tab_action(const snapshot_t *s, int action, double *delay)
{
    switch (g_tab) {
    case TAB_LAYOUT:
        return layout_action(action);
    case TAB_COLUMNS:
        return columns_action(action);
    case TAB_COLORS:
        if (action == A_S_TOGGLE)
            set_theme(g_sel[TAB_COLORS]);
        else if (action == A_S_MORE)
            g_role_scroll += 4;
        else if (action == A_S_LESS)
            g_role_scroll -= 4;
        if (g_role_scroll < 0)
            g_role_scroll = 0;
        if (g_role_scroll > ROLE_COUNT - 1)
            g_role_scroll = ROLE_COUNT - 1;
        return UI_REQ_NONE;
    default:
        if (action == A_S_TOGGLE)
            return ui_option_change(s, g_sel[TAB_GENERAL],
                                    g_sel[TAB_GENERAL] == OPT_DELAY ? 1 : 0,
                                    delay);
        if (action == A_S_MORE || action == A_S_LESS)
            return ui_option_change(s, OPT_DELAY, action == A_S_MORE ? 1 : -1,
                                    delay);
        return UI_REQ_NONE;
    }
}

/* Keys of a chooser or the size field. */
static int sub_key(int key)
{
    const keybind_t *b = keys_lookup(KCTX_SETUP_LIST, key);

    if (b && b->action == A_S_CANCEL) {
        g_sub = SUB_NONE;
        return UI_REQ_NONE;
    }
    if (g_sub == SUB_SIZE) {
        if (b && b->action == A_S_ACCEPT && key != ' ')
            return size_accept();
        if ((key == 127 || key == 8) && g_size_len > 0)
            g_size[--g_size_len] = '\0';
        else if (key == 0x15)
            g_size[g_size_len = 0] = '\0';
        else if (key > ' ' && key < 0x7F && g_size_len + 1 < (int)sizeof g_size) {
            g_size[g_size_len++] = (char)key;
            g_size[g_size_len] = '\0';
        }
        return UI_REQ_NONE;
    }
    if (b && b->action == A_S_ACCEPT)
        return choice_accept();
    switch (key) {
    case KEY_UP: case 'k':    move_sel(-1); break;
    case KEY_DOWN: case 'j':  move_sel(1); break;
    case KEY_PGUP:            move_sel(-10); break;
    case KEY_PGDN:            move_sel(10); break;
    case KEY_HOME:            g_csel = 0; break;
    case KEY_END:             g_csel = g_nchoice - 1; break;
    default:
        /* a letter jumps to the next choice that starts with it */
        if (key > ' ' && key < 0x7F) {
            int i;

            for (i = 1; i <= g_nchoice; i++) {
                int k = (g_csel + i) % g_nchoice;

                const char *name = g_choice[k];

                if (g_sub == SUB_METRIC && strchr(name, ':'))
                    name = strchr(name, ':') + 1;
                if (name[0] == key) {
                    g_csel = k;
                    break;
                }
            }
        }
        break;
    }
    return UI_REQ_NONE;
}

int setup_key(const snapshot_t *s, int key, double *delay)
{
    const keybind_t *b;
    int n;

    if (g_sub != SUB_NONE)
        return sub_key(key);
    b = keys_lookup(setup_ctx(), key);
    if (!b)
        b = keys_lookup(KCTX_SETUP, key);
    if (!b)
        return UI_REQ_NONE;
    n = list_len(g_tab);
    switch (b->action) {
    case A_S_CLOSE:
        setup_close();
        ui_message("setup closed (W saves)");
        return UI_REQ_NONE;
    case A_SAVE:
        ui_save_config();
        return UI_REQ_NONE;
    case A_S_TAB_NEXT: g_tab = (g_tab + 1) % NTABS; break;
    case A_S_TAB_PREV: g_tab = (g_tab + NTABS - 1) % NTABS; break;
    case A_S_TAB:      g_tab = key - '1'; break;
    case A_S_UP:       move_sel(-1); break;
    case A_S_DOWN:     move_sel(1); break;
    case A_S_PGUP:     move_sel(-(g_list_h > 1 ? g_list_h - 1 : 1)); break;
    case A_S_PGDN:     move_sel(g_list_h > 1 ? g_list_h - 1 : 1); break;
    case A_S_FIRST:    g_sel[g_tab] = 0; break;
    case A_S_LAST:     g_sel[g_tab] = n - 1; break;
    case A_GROW:
        {
            char msg[128];
            int panel = layout_node_panel(sel_node());

            if (g_tab != TAB_LAYOUT || panel < 0) {
                ui_message("select a panel in the Layout tab to resize it");
                break;
            }
            layout_grow(panel, key == KEY_ALT_RIGHT ? 1 : key == KEY_ALT_LEFT
                        ? -1 : 0, key == KEY_ALT_DOWN ? 1 : key == KEY_ALT_UP
                        ? -1 : 0, msg, sizeof msg);
            ui_message("%s", msg);
        }
        break;
    default:
        return tab_action(s, b->action, delay);
    }
    /* the Colors list applies the theme as the selection moves */
    if (g_tab == TAB_COLORS &&
        (b->action == A_S_UP || b->action == A_S_DOWN ||
         b->action == A_S_FIRST || b->action == A_S_LAST ||
         b->action == A_S_PGUP || b->action == A_S_PGDN) &&
        strcmp(theme_name_at(g_sel[TAB_COLORS]), theme_name()) != 0)
        set_theme(g_sel[TAB_COLORS]);
    return UI_REQ_NONE;
}

/* ------------------------------------------------------------------ */
/* mouse                                                               */
/* ------------------------------------------------------------------ */

int setup_mouse(const snapshot_t *s, const term_mouse_t *m, double *delay)
{
    int wheel = m->button == MOUSE_WHEEL_UP || m->button == MOUSE_WHEEL_DOWN;
    int row, i;

    if (wheel) {
        if (g_tab == TAB_COLORS && g_sub == SUB_NONE &&
            m->y >= g_list_y + theme_count() + 1)
            return tab_action(s, m->button == MOUSE_WHEEL_UP ? A_S_LESS
                              : A_S_MORE, delay);
        move_sel(m->button == MOUSE_WHEEL_UP ? -3 : 3);
        if (g_tab == TAB_COLORS && g_sub == SUB_NONE)
            set_theme(g_sel[TAB_COLORS]);
        return UI_REQ_NONE;
    }
    if (m->y == g_pane.y) {
        for (i = 0; i < NTABS; i++)
            if (m->x >= g_tab_x[i] && m->x < g_tab_x[i + 1]) {
                g_tab = i;
                g_sub = SUB_NONE;
            }
        return UI_REQ_NONE;
    }
    if (m->y < g_list_y || m->y >= g_list_y + g_list_h)
        return UI_REQ_NONE;
    row = g_list_first + m->y - g_list_y;
    if (g_sub != SUB_NONE) {
        if (g_sub == SUB_SIZE)
            return UI_REQ_NONE;
        if (row >= 0 && row < g_nchoice) {
            g_csel = row;
            return choice_accept();
        }
        return UI_REQ_NONE;
    }
    if (g_tab == TAB_COLORS) {
        if (row >= 0 && row < theme_count())
            set_theme(row);
        return UI_REQ_NONE;
    }
    if (row < 0 || row >= list_len(g_tab))
        return UI_REQ_NONE;
    if (g_tab == TAB_COLUMNS) {
        g_sel[g_tab] = row;
        /* the check box toggles; the name selects */
        if (m->x < g_pane.x + 5)
            return columns_action(A_S_TOGGLE);
        return UI_REQ_NONE;
    }
    if (g_tab == TAB_GENERAL) {
        int again = g_sel[g_tab] == row;

        g_sel[g_tab] = row;
        if (again || row != OPT_DELAY)
            return ui_option_change(s, row, row == OPT_DELAY ? 1 : 0, delay);
        return UI_REQ_NONE;
    }
    g_sel[g_tab] = row;
    return UI_REQ_NONE;
}

/* ------------------------------------------------------------------ */
/* drawing                                                             */
/* ------------------------------------------------------------------ */

/* First item to show so that sel is visible in rows rows. */
static int scroll_for(int *scroll, int sel, int n, int rows)
{
    if (rows < 1)
        rows = 1;
    if (sel < *scroll)
        *scroll = sel;
    if (sel >= *scroll + rows)
        *scroll = sel - rows + 1;
    if (*scroll > n - rows)
        *scroll = n - rows;
    if (*scroll < 0)
        *scroll = 0;
    return *scroll;
}

static void draw_row(rect_t p, int y, int selected, const char *text,
                     style_t st)
{
    style_t sel = theme_style(ROLE_SELECTION);

    if (selected)
        cv_fill((rect_t){ p.x, y, p.w, 1 }, ' ', sel);
    cv_text(p.x + 1, y, p.w - 2, text, selected ? sel : st);
}

static void draw_legend(rect_t p, int y, const char *const *lines, int n)
{
    int i;

    for (i = 0; i < n && y + i < p.y + p.h; i++)
        cv_text(p.x + 1, y + i, p.w - 2, lines[i], theme_style(ROLE_DIM));
}

static void draw_layout_tab(rect_t p, int y, int rows)
{
    int first, i, k;
    char line[96];

    load_items();
    first = scroll_for(&g_scroll[TAB_LAYOUT], g_sel[TAB_LAYOUT], g_nitems, rows);
    g_list_first = first;
    for (i = 0; i < rows && first + i < g_nitems; i++) {
        const layout_item_t *it = &g_items[first + i];
        int sel = first + i == g_sel[TAB_LAYOUT];
        size_t len = 0;

        for (k = 0; k < it->depth && len + 3 < sizeof line; k++) {
            line[len++] = ' ';
            line[len++] = ' ';
        }
        snprintf(line + len, sizeof line - len, "%s", it->text);
        draw_row(p, y + i, sel, line, theme_style(it->split ? ROLE_LABEL
                                                            : ROLE_VALUE));
    }
}

static void draw_columns_tab(rect_t p, int y, int rows)
{
    const column_t *order[64];
    int n = column_order(order, 64), first, i;

    first = scroll_for(&g_scroll[TAB_COLUMNS], g_sel[TAB_COLUMNS], n, rows);
    g_list_first = first;
    for (i = 0; i < rows && first + i < n; i++) {
        const column_t *c = order[first + i];
        int on = columns_active_pos(c) >= 0, sel = first + i == g_sel[TAB_COLUMNS];
        char line[96];

        snprintf(line, sizeof line, "[%s] %-8s %-8s %s",
                 on ? (glyphs_ascii() ? "x" : glyph_check()) : " ",
                 c->id, c->title,
                 columns_sort_col() == c
                     ? (columns_sort_desc() ? glyph_arrow_down()
                                            : glyph_arrow_up())
                     : "");
        draw_row(p, y + i, sel, line, theme_style(on ? ROLE_VALUE : ROLE_DIM));
    }
}

static void draw_colors_tab(rect_t p, int y, int rows)
{
    int i, r, nt = theme_count();

    g_list_first = 0;
    for (i = 0; i < nt && i < rows; i++) {
        char line[64];
        int cur = strcmp(theme_name_at(i), theme_name()) == 0;

        snprintf(line, sizeof line, "(%s) %s", cur ? "*" : " ",
                 theme_name_at(i));
        draw_row(p, y + i, i == g_sel[TAB_COLORS], line,
                 theme_style(ROLE_VALUE));
    }
    y += nt;
    rows -= nt;
    if (rows < 2)
        return;
    {
        char head[64];

        snprintf(head, sizeof head, "roles (color.<role> = ...)%s",
                 theme_overrides() ? ", mtoprc" : "");
        cv_hline(p.x, y, p.w, theme_style(ROLE_BORDER));
        cv_text(p.x + 1, y, p.w - 2, head, theme_style(ROLE_DIM));
    }
    y++;
    rows--;
    if (g_role_scroll > ROLE_COUNT - rows)
        g_role_scroll = ROLE_COUNT - rows;
    if (g_role_scroll < 0)
        g_role_scroll = 0;
    for (i = 0; i < rows && g_role_scroll + i < ROLE_COUNT; i++) {
        r = g_role_scroll + i;
        cv_text(p.x + 1, y + i, 15, theme_role_name(r), theme_style(ROLE_DIM));
        if (p.w > 18) {
            style_t st = theme_style(r);

            cv_fill((rect_t){ p.x + 17, y + i, p.w - 18, 1 }, ' ', st);
            cv_text(p.x + 18, y + i, p.w - 19, "Sample 42%", st);
        }
    }
}

static void draw_general_tab(rect_t p, int y, int rows)
{
    int i;

    g_list_first = 0;
    for (i = 0; i < OPT_COUNT && i < rows; i++) {
        char line[96], val[32];

        snprintf(line, sizeof line, "%-22s %s", ui_option_label(i),
                 ui_option_value(i, val, sizeof val));
        draw_row(p, y + i, i == g_sel[TAB_GENERAL], line,
                 theme_style(ROLE_VALUE));
    }
}

static void draw_chooser(rect_t p, int y, int rows)
{
    int first, i;
    const char *title = g_sub == SUB_PRESET ? "Load which layout?"
                      : g_sub == SUB_METRIC ? "Which metric?"
                      : g_op == OP_REPLACE ? "Change the panel to:"
                      : g_op == OP_SPLIT_V ? "New panel below:"
                      : "New panel to the right:";

    cv_text(p.x + 1, y, p.w - 2, title, theme_style(ROLE_LABEL));
    y++;
    rows--;
    if (g_sub == SUB_SIZE) {
        char line[64];

        g_list_first = 0;
        cv_text(p.x + 1, y - 1, p.w - 2, "Size of the first side:",
                theme_style(ROLE_LABEL));
        snprintf(line, sizeof line, "%s_", g_size);
        cv_text(p.x + 1, y, p.w - 2, line, theme_style(ROLE_SELECTION));
        cv_text(p.x + 1, y + 2, p.w - 2, "40% (of the space), 12 (rows or",
                theme_style(ROLE_DIM));
        cv_text(p.x + 1, y + 3, p.w - 2, "columns) or auto. Enter: ok",
                theme_style(ROLE_DIM));
        return;
    }
    first = scroll_for(&g_cscroll, g_csel, g_nchoice, rows);
    g_list_first = first;
    g_list_y = y;
    g_list_h = rows;
    for (i = 0; i < rows && first + i < g_nchoice; i++)
        draw_row(p, y + i, first + i == g_csel, g_choice[first + i],
                 theme_style(ROLE_VALUE));
}

/* Mark the selected node on the live layout: a panel's title row, a
 * split's border. */
static void highlight_node(rect_t area)
{
    int node = sel_node();
    rect_t r = layout_node_rect(node);
    style_t st = theme_style(ROLE_SELECTION);

    if (area.w <= 0 || node < 0 || r.w <= 0 || r.h <= 0)
        return;
    if (layout_node_panel(node) >= 0) {
        cv_restyle((rect_t){ r.x, r.y, r.w, 1 }, st);
        return;
    }
    if (layout_node_vertical(node)) {
        rect_t rb = layout_node_rect(layout_node_child(node, 1));

        if (rb.h > 0)
            cv_restyle((rect_t){ rb.x, rb.y, rb.w, 1 }, st);
    } else {
        rect_t ra = layout_node_rect(layout_node_child(node, 0));

        if (ra.x + ra.w < r.x + r.w)
            cv_restyle((rect_t){ ra.x + ra.w, r.y, 1, r.h }, st);
    }
}

void setup_draw(const snapshot_t *s, rect_t p, rect_t area)
{
    static const char *const LEGEND[NTABS][3] = {
        { "h v split right/below  c kind",
          "Del remove  s swap  p preset",
          "+ - e size  Alt+arrows resize" },
        { "Space show/hide  [ ] move",
          "s sort by it (again: invert)", "" },
        { "Up Down theme  [ ] roles",
          "color.<role> lines in mtoprc", "" },
        { "Space toggle  + - delay", "", "" },
    };
    int x, i, y, rows, legend = 3;

    (void)s;
    g_pane = p;
    cv_fill(p, ' ', theme_style(ROLE_DEFAULT));
    if (p.w < 10 || p.h < 6)
        return;

    /* tabs */
    x = p.x;
    for (i = 0; i < NTABS; i++) {
        char t[16];

        snprintf(t, sizeof t, " %s ", TAB_NAMES[i]);
        g_tab_x[i] = x;
        x += cv_text(x, p.y, p.x + p.w - x, t,
                     theme_style(i == g_tab ? ROLE_TITLE_FOCUS : ROLE_TITLE));
    }
    g_tab_x[NTABS] = x;
    cv_hline(p.x, p.y + 1, p.w, theme_style(ROLE_BORDER_FOCUS));

    y = p.y + 2;
    rows = p.h - 2 - legend - 1;
    if (rows < 3) {
        legend = 0;
        rows = p.h - 2;
    }
    g_list_y = y;
    g_list_h = rows;
    if (g_sub != SUB_NONE)
        draw_chooser(p, y, rows);
    else if (g_tab == TAB_LAYOUT)
        draw_layout_tab(p, y, rows);
    else if (g_tab == TAB_COLUMNS)
        draw_columns_tab(p, y, rows);
    else if (g_tab == TAB_COLORS)
        draw_colors_tab(p, y, rows);
    else
        draw_general_tab(p, y, rows);

    if (legend) {
        y = p.y + p.h - legend;
        cv_hline(p.x, y - 1, p.w, theme_style(ROLE_BORDER));
        draw_legend(p, y, LEGEND[g_tab], legend);
    }
    if (g_tab == TAB_LAYOUT)
        highlight_node(area);
}
