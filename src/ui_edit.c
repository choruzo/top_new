/*
 * ui_edit.c - line editing: the / filter line and the keys of the rule
 * form and the ttl prompt.
 *
 * Part of the user interface split out of ui.c; what the ui_*.c files
 * share is declared in ui_internal.h.
 */
#define _GNU_SOURCE

#include "ui_internal.h"

/* A UTF-8 character still arriving byte by byte (keys come one byte at
 * a time): its bytes so far and its length. */
static char g_upend[4];
static int g_upn, g_uneed;

void edit_set(const char *text)
{
    g_upn = 0;
    snprintf(g_edit, sizeof g_edit, "%s", text);
    if ((int)strlen(g_edit) > g_ecap - 1)
        g_edit[g_ecap - 1] = '\0';
    g_elen = g_ecur = (int)strlen(g_edit);
}

/* ------------------------------------------------------------------ */
/* the filter line                                                     */
/* ------------------------------------------------------------------ */

static int prev_char(int i)
{
    if (i > 0)
        i--;
    while (i > 0 && (g_edit[i] & 0xC0) == 0x80)
        i--;
    return i;
}

static int next_char(int i)
{
    if (i < g_elen)
        i++;
    while (i < g_elen && (g_edit[i] & 0xC0) == 0x80)
        i++;
    return i;
}

static void edit_delete(int from, int to)
{
    if (to <= from)
        return;
    memmove(g_edit + from, g_edit + to, (size_t)(g_elen - to + 1));
    g_elen -= to - from;
    g_ecur = from;
}

/* Editing keys shared by the filter line and the form: 1 if the text
 * changed, 0 if only the cursor moved, -1 if not an editing action. */
static int edit_action(int action)
{
    int i;

    g_upn = 0;
    switch (action) {
    case A_F_BACKSPACE: edit_delete(prev_char(g_ecur), g_ecur); break;
    case A_F_DELETE:    edit_delete(g_ecur, next_char(g_ecur)); break;
    case A_F_ERASE:     edit_delete(0, g_elen); break;
    case A_F_ERASE_WORD:
        i = g_ecur;
        while (i > 0 && g_edit[i - 1] == ' ')
            i--;
        while (i > 0 && g_edit[i - 1] != ' ')
            i--;
        edit_delete(i, g_ecur);
        break;
    case A_F_LEFT:      g_ecur = prev_char(g_ecur); return 0;
    case A_F_RIGHT:     g_ecur = next_char(g_ecur); return 0;
    case A_F_HOME:      g_ecur = 0; return 0;
    case A_F_END:       g_ecur = g_elen; return 0;
    default:            return -1;
    }
    return 1;
}

static int insert_bytes(const char *b, int n)
{
    if (g_elen + n > g_ecap - 1)
        return 0;
    memmove(g_edit + g_ecur + n, g_edit + g_ecur,
            (size_t)(g_elen - g_ecur + 1));
    memcpy(g_edit + g_ecur, b, (size_t)n);
    g_ecur += n;
    g_elen += n;
    return 1;
}

/*
 * Printable ASCII and UTF-8 characters go into the text; a byte that is
 * not part of valid UTF-8 (a stray continuation byte, a Latin-1 terminal
 * sending 0xBF for an inverted question mark) becomes '?', so the text
 * is always valid UTF-8. Returns 1 if the text changed.
 */
static int edit_insert(int key)
{
    int changed = 0;

    if (key < 0x20 || key >= 0x100 || key == 0x7F) {
        g_upn = 0;
        return 0;
    }
    if (g_upn > 0 && (key & 0xC0) != 0x80) {
        changed = insert_bytes("?", 1);         /* truncated sequence */
        g_upn = 0;
    }
    if (key < 0x80) {
        char c = (char)key;

        return insert_bytes(&c, 1) | changed;
    }
    if ((key & 0xC0) == 0x80) {
        if (g_upn == 0)
            return insert_bytes("?", 1);
        g_upend[g_upn++] = (char)key;
        if (g_upn < g_uneed)
            return changed;
        g_upn = 0;
        {
            char tmp[5];

            memcpy(tmp, g_upend, (size_t)g_uneed);
            tmp[g_uneed] = '\0';
            if (cv_utf8_len(tmp) != g_uneed ||
                ((unsigned char)tmp[0] == 0xC2 && (unsigned char)tmp[1] <= 0x9F))
                return insert_bytes("?", 1);    /* overlong, surrogate, C1 */
            return insert_bytes(tmp, g_uneed);
        }
    }
    g_uneed = key >= 0xC2 && key <= 0xDF ? 2
            : key >= 0xE0 && key <= 0xEF ? 3
            : key >= 0xF0 && key <= 0xF4 ? 4 : 0;
    if (g_uneed == 0)
        return insert_bytes("?", 1) | changed;  /* 0xC0, 0xC1, 0xF5.. */
    g_upend[0] = (char)key;
    g_upn = 1;
    return changed;
}

int filter_action(const snapshot_t *s, int action, int key)
{
    switch (action) {
    case A_F_ACCEPT:
        g_mode = MODE_LIST;
        return UI_REQ_NONE;
    case A_F_CANCEL:
        g_elen = g_ecur = 0;
        g_edit[0] = '\0';
        g_mode = MODE_LIST;
        break;
    case A_PANEL:
        return panel_key(s, key);
    default:
        if (edit_action(action) <= 0)
            return UI_REQ_NONE;
        break;
    }
    /* the text changed: filter as you type */
    view_set_text(g_edit);
    refilter(s);
    return UI_REQ_NONE;
}

int filter_key(const snapshot_t *s, int key)
{
    const keybind_t *b = keys_lookup(KCTX_FILTER, key);

    if (b)
        return filter_action(s, b->action, key);
    if (edit_insert(key)) {
        view_set_text(g_edit);
        refilter(s);
    }
    return UI_REQ_NONE;
}

/* The rule form and the ttl prompt: their own Enter / Esc / Tab, the
 * filter line's editing keys, validation after every change. */
int form_action(int action, int key)
{
    const keybind_t *b;

    switch (action) {
    case A_E_ACCEPT: form_accept(); return UI_REQ_NONE;
    case A_E_CANCEL:
        g_mode = MODE_LIST;
        ui_message(g_form.kind == FORM_TTL ? "rules kept here" : "no rule added");
        return UI_REQ_NONE;
    case A_E_NEXT: case A_E_PREV:
        if (g_form.kind == FORM_RULE)
            form_template(action == A_E_NEXT ? 1 : -1);
        return UI_REQ_NONE;
    default:
        break;
    }
    b = keys_lookup(KCTX_FILTER, key);
    if (b && b->action != A_F_ACCEPT && b->action != A_F_CANCEL &&
        b->action != A_PANEL) {
        if (edit_action(b->action) > 0)
            form_validate();
        return UI_REQ_NONE;
    }
    if (edit_insert(key))
        form_validate();
    return UI_REQ_NONE;
}

int form_key(int key)
{
    const keybind_t *b = keys_lookup(KCTX_FORM, key);

    return form_action(b ? b->action : A_NONE, key);
}
