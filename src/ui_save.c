/*
 * ui_save.c - setup services, saving the settings to mtoprc (W),
 * profiles and the options of the setup screen.
 *
 * Part of the user interface split out of ui.c; what the ui_*.c files
 * share is declared in ui_internal.h.
 */
#define _GNU_SOURCE

#include "ui_internal.h"

static const char *const SAVE_KEYS[SK_COUNT] = {
    "layout", "columns", "sort", "theme", "delay", "tree", "cmdline",
    "hide_kthreads", "threads", "mouse", "ascii",
};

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
void save_value(int k, char *buf, size_t n)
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

void profile_answer(int yes)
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
void menu_profiles(void)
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
