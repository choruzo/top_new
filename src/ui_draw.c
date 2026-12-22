/*
 * ui_draw.c - drawing helpers shared by the frame and the dialogs: boxes,
 * the key hints, the edit field, the filter line and the bottom bar.
 *
 * Part of the user interface split out of ui.c; what the ui_*.c files
 * share is declared in ui_internal.h.
 */
#define _GNU_SOURCE

#include "ui_internal.h"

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
void draw_too_small(void)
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
void draw_box(rect_t r, const char *title)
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
void draw_field(int x, int y, int fw, style_t st)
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
int detail_focused(void)
{
    panel_t *fp = layout_panel(g_focus);

    return fp && fp->ops == &PANEL_DETAIL && detail_pid() > 0;
}

void draw_status(void)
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
