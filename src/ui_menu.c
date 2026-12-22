/*
 * ui_menu.c - the pop-up menus: users, sort column, signals, background
 * guards and profiles; their keys and their drawing.
 *
 * Part of the user interface split out of ui.c; what the ui_*.c files
 * share is declared in ui_internal.h.
 */
#define _GNU_SOURCE

#include "ui_internal.h"

#define JUMP_SECONDS  1.0       /* type-ahead in menus                    */

/* target of the open signals menu (no marks: one process) */
static struct {
    int multi;                  /* to every mark */
    int pid;
    unsigned long long starttime;
    char comm[64];
} g_sigtarget;

/* ------------------------------------------------------------------ */
/* menus                                                               */
/* ------------------------------------------------------------------ */

static int cmp_uid_name(const void *a, const void *b)
{
    uid_t x = *(const uid_t *)a, y = *(const uid_t *)b;
    int r = strcmp(user_of(x), user_of(y));

    return r ? r : (x > y) - (x < y);
}

void menu_add(const char *label, long long value, int mark)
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
void menu_users(const snapshot_t *s)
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

void open_menu(const snapshot_t *s, int kind)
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

int menu_accept(const snapshot_t *s)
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

void menu_move(int delta)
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
int menu_key(const snapshot_t *s, int key)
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

void draw_menu(void)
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
