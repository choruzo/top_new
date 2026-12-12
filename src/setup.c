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
#include <stdlib.h>
#include <string.h>

#include "columns.h"
#include "glyphs.h"
#include "keys.h"
#include "layout.h"
#include "panel.h"
#include "profile.h"
#include "sysstats.h"
#include "theme.h"
#include "ui.h"

enum { TAB_LAYOUT, TAB_COLUMNS, TAB_COLORS, TAB_GENERAL, TAB_PROFILES,
       NTABS };
static const char *const TAB_NAMES[NTABS] = {
    "Layout", "Columns", "Colors", "General", "Profiles"
};
/* when the long names do not fit the pane */
static const char *const TAB_SHORT[NTABS] = {
    "Layout", "Cols", "Colors", "Gen", "Prof"
};

/* the choosers inside the Layout tab, and the size field */
enum { SUB_NONE, SUB_KIND, SUB_METRIC, SUB_PRESET, SUB_SIZE, SUB_NAME };
enum { OP_SPLIT_H, OP_SPLIT_V, OP_REPLACE };

#define ITEMS_MAX (2 * LAYOUT_MAX_PANELS)
#define CHOICES_MAX 48

static int g_open;
static int g_tab;
static int g_sel[NTABS], g_scroll[NTABS];
static int g_role_scroll;           /* Colors: first role shown */
static int g_role_y, g_role_rows;   /* Colors: where the roles were drawn */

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

/* Profiles tab: row 0 is "(none)", then the saved profiles. The list is
 * read from the directory when the tab needs it after a change, never
 * on every frame. */
static char g_pnames[PROFILE_LIST_MAX][PROFILE_NAME_MAX];
static int g_npnames, g_pstale = 1;
static char g_pname[PROFILE_NAME_MAX];  /* the new name being typed */
static int g_pname_len;

/* ------------------------------------------------------------------ */
/* colour editor (Colors tab, Enter on a role)                         */
/* ------------------------------------------------------------------ */

/*
 * Every change is applied to the theme at once (theme_role_set()), so
 * the live layout next to the pane shows it; Esc puts back the override
 * the role had when the editor opened, or none.
 */
enum { EF_FG, EF_FR, EF_FGG, EF_FB, EF_BG, EF_BR, EF_BGG, EF_BB,
       EF_ATTR, EF_PAL, EF_COUNT };

/* the short palette: greys, then the six hues dark and bright */
static const uint32_t PALETTE[] = {
    0x000000, 0x808080, 0xc0c0c0, 0xffffff,
    0xe06c75, 0xff0000, 0xe5c07b, 0xffff00, 0x98c379, 0x00ff00,
    0x56b6c2, 0x00ffff, 0x61afef, 0x0000ff, 0xc678dd, 0xff00ff,
};
#define NPALETTE ((int)(sizeof PALETTE / sizeof PALETTE[0]))

static const char *const ATTR_NAMES[3] = { "bold", "dim", "reverse" };
static const uint8_t ATTR_BITS[3] = { ATTR_BOLD, ATTR_DIM, ATTR_REVERSE };

static struct {
    int open, role, field;
    int def[2];             /* fg, bg: the terminal's colour        */
    int rgb[2][3];          /* their RGB, kept while "default" too  */
    uint8_t attr;
    int attr_cur, pal_cur, target;  /* target: 0 fg, 1 bg           */
    int hex;                /* typing #rrggbb into target            */
    char hexbuf[8];
    int hexlen;
    int was_custom;
    char orig[64];          /* the override it had, to restore      */
} E;

/* geometry of the last editor draw, for the mouse */
#define EROWS_MAX 64
static struct {
    int y0, n;
    signed char kind[EROWS_MAX];    /* EF_* or -1 */
    int bar_x, bar_w;               /* the channel bars             */
    int pal_x, pal_sw;              /* palette swatches             */
    int attr_x[4];                  /* attribute item boundaries    */
} EG;

static void edit_load(void)
{
    style_t st = theme_role_get(E.role);
    uint32_t c[2] = { st.fg, st.bg };
    /* a "default" colour starts from something close to what it shows */
    static const int fallback[2][3] = { { 0xd0, 0xd0, 0xd0 },
                                        { 0x20, 0x20, 0x20 } };
    int i, k;

    for (i = 0; i < 2; i++) {
        E.def[i] = c[i] == COLOR_DEFAULT;
        for (k = 0; k < 3; k++)
            E.rgb[i][k] = E.def[i] ? fallback[i][k]
                        : (int)((c[i] >> (16 - 8 * k)) & 255);
    }
    E.attr = st.attr;
}

static style_t edit_style(void)
{
    style_t st;

    st.fg = E.def[0] ? COLOR_DEFAULT
          : COLOR_RGB(E.rgb[0][0], E.rgb[0][1], E.rgb[0][2]);
    st.bg = E.def[1] ? COLOR_DEFAULT
          : COLOR_RGB(E.rgb[1][0], E.rgb[1][1], E.rgb[1][2]);
    st.attr = E.attr;
    return st;
}

static void edit_apply(void)
{
    theme_role_set(E.role, edit_style());
}

static void edit_open(int role)
{
    memset(&E, 0, sizeof E);
    E.open = 1;
    E.role = role;
    E.was_custom = theme_role_spec(role, E.orig, sizeof E.orig);
    edit_load();
}

static void edit_close(int keep)
{
    char spec[64], err[256];
    const char *name = theme_role_name(E.role);

    if (!keep) {
        if (E.was_custom)
            theme_override(name, E.orig, err, sizeof err);
        else
            theme_role_reset(E.role);
        ui_message("color.%s: unchanged", name);
    } else if (theme_role_spec(E.role, spec, sizeof spec)) {
        ui_message("color.%s = %s (W saves)", name, spec);
    } else {
        ui_message("color.%s: the theme's (W saves)", name);
    }
    E.open = 0;
    E.hex = 0;
}

static int field_color(int f)
{
    return f >= EF_FG && f <= EF_FB ? 0 : f >= EF_BG && f <= EF_BB ? 1 : -1;
}

static void edit_field(int f)
{
    if (f < 0)
        f = 0;
    if (f >= EF_COUNT)
        f = EF_COUNT - 1;
    E.field = f;
    if (field_color(f) >= 0)
        E.target = field_color(f);
}

static void set_rgb(int c, uint32_t rgb)
{
    E.def[c] = 0;
    E.rgb[c][0] = (int)((rgb >> 16) & 255);
    E.rgb[c][1] = (int)((rgb >> 8) & 255);
    E.rgb[c][2] = (int)(rgb & 255);
    edit_apply();
}

static void step_channel(int f, int d)
{
    int c = field_color(f), k = f - (c ? EF_BR : EF_FR), *v;

    if (c < 0 || k < 0 || k > 2)
        return;
    v = &E.rgb[c][k];
    *v += d;
    if (*v < 0)
        *v = 0;
    if (*v > 255)
        *v = 255;
    E.def[c] = 0;
    edit_apply();
}

static void toggle_attr(int i)
{
    E.attr ^= ATTR_BITS[i];
    E.attr_cur = i;
    edit_apply();
}

static void pick_palette(int i)
{
    if (i < 0 || i >= NPALETTE)
        return;
    E.pal_cur = i;
    set_rgb(E.target, PALETTE[i]);
}

static int hex_digit(int c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
           (c >= 'A' && c <= 'F');
}

static void hex_accept(void)
{
    char six[7];
    unsigned long v;

    E.hex = 0;
    if (E.hexlen == 3) {
        int i;

        for (i = 0; i < 3; i++)
            six[2 * i] = six[2 * i + 1] = E.hexbuf[i];
        six[6] = '\0';
    } else if (E.hexlen == 6) {
        memcpy(six, E.hexbuf, 7);
    } else {
        ui_message("type 6 (or 3) hex digits: #rrggbb");
        return;
    }
    v = strtoul(six, NULL, 16);
    set_rgb(E.target, (uint32_t)v);
}

static int hex_key(int key)
{
    if (key == KEY_ESC) {
        E.hex = 0;
    } else if (key == '\r' || key == '\n') {
        hex_accept();
    } else if (key == 127 || key == 8) {
        if (E.hexlen > 0)
            E.hexbuf[--E.hexlen] = '\0';
        else
            E.hex = 0;
    } else if (key == 0x15) {
        E.hexbuf[E.hexlen = 0] = '\0';
    } else if (hex_digit(key) && E.hexlen < 6) {
        E.hexbuf[E.hexlen++] = (char)(key >= 'A' && key <= 'F'
                                      ? key - 'A' + 'a' : key);
        E.hexbuf[E.hexlen] = '\0';
    }
    return UI_REQ_NONE;
}

static int edit_key(int key)
{
    const keybind_t *b;

    if (E.hex)
        return hex_key(key);
    b = keys_lookup(KCTX_SETUP_COLOR, key);
    if (!b)
        return UI_REQ_NONE;
    switch (b->action) {
    case A_C_ACCEPT:  edit_close(1); break;
    case A_C_CANCEL:  edit_close(0); break;
    case A_C_UP:      edit_field(E.field - 1); break;
    case A_C_DOWN:    edit_field(E.field + 1); break;
    case A_C_SECTION:
        {
            static const int first[] = { EF_FG, EF_BG, EF_ATTR, EF_PAL };
            int i, cur = 0, n = 4;

            for (i = 0; i < n; i++)
                if (E.field >= first[i])
                    cur = i;
            cur = (cur + (key == KEY_BTAB ? n - 1 : 1)) % n;
            edit_field(first[cur]);
        }
        break;
    case A_C_LESS: case A_C_MORE: case A_C_LESS16: case A_C_MORE16:
        {
            int big = b->action == A_C_LESS16 || b->action == A_C_MORE16;
            int d = b->action == A_C_LESS || b->action == A_C_LESS16 ? -1 : 1;

            if (E.field == EF_ATTR)
                E.attr_cur = (E.attr_cur + 3 + d) % 3;
            else if (E.field == EF_PAL)
                E.pal_cur = (E.pal_cur + NPALETTE + d * (big ? 4 : 1))
                            % NPALETTE;
            else if (E.field == EF_FG || E.field == EF_BG)
                ui_message("Down to the R G B rows, Space for default, # to type");
            else
                step_channel(E.field, d * (big ? 16 : 1));
        }
        break;
    case A_C_TOGGLE:
        if (E.field == EF_FG || E.field == EF_BG) {
            E.def[E.target] = !E.def[E.target];
            edit_apply();
        } else if (E.field == EF_ATTR) {
            toggle_attr(E.attr_cur);
        } else if (E.field == EF_PAL) {
            pick_palette(E.pal_cur);
        }
        break;
    case A_C_HEX:
        E.hex = 1;
        E.hexlen = 0;
        E.hexbuf[0] = '\0';
        break;
    case A_C_BOLD:    toggle_attr(0); break;
    case A_C_DIM:     toggle_attr(1); break;
    case A_C_REVERSE: toggle_attr(2); break;
    case A_C_RESET:
        theme_role_reset(E.role);
        edit_load();
        ui_message("%s: the theme's colours (Esc restores)",
                   theme_role_name(E.role));
        break;
    default:
        break;
    }
    return UI_REQ_NONE;
}

static int edit_mouse(const term_mouse_t *m)
{
    int wheel = m->button == MOUSE_WHEEL_UP || m->button == MOUSE_WHEEL_DOWN;
    int row = m->y - EG.y0, f, i;

    if (row < 0 || row >= EG.n || EG.kind[row] < 0) {
        if (wheel)
            edit_field(E.field + (m->button == MOUSE_WHEEL_UP ? -1 : 1));
        return UI_REQ_NONE;
    }
    f = EG.kind[row];
    if (E.hex)
        E.hex = 0;
    if (wheel) {
        int d = m->button == MOUSE_WHEEL_UP ? 1 : -1;

        if (field_color(f) >= 0 && f != EF_FG && f != EF_BG) {
            edit_field(f);
            step_channel(f, 4 * d);
        } else {
            edit_field(E.field - d);
        }
        return UI_REQ_NONE;
    }
    switch (f) {
    case EF_FG: case EF_BG:
        if (E.field == f) {             /* again: default <-> RGB */
            E.def[field_color(f)] = !E.def[field_color(f)];
            edit_apply();
        }
        edit_field(f);
        break;
    case EF_ATTR:
        edit_field(f);
        for (i = 0; i < 3; i++)
            if (m->x >= EG.attr_x[i] && m->x < EG.attr_x[i + 1])
                toggle_attr(i);
        break;
    case EF_PAL:
        edit_field(f);
        if (EG.pal_sw > 0 && m->x >= EG.pal_x &&
            m->x < EG.pal_x + EG.pal_sw * NPALETTE)
            pick_palette((m->x - EG.pal_x) / EG.pal_sw);
        break;
    default:
        edit_field(f);
        if (EG.bar_w > 1 && m->x >= EG.bar_x && m->x < EG.bar_x + EG.bar_w) {
            int c = field_color(f), k = f - (c ? EF_BR : EF_FR);

            E.rgb[c][k] = (m->x - EG.bar_x) * 255 / (EG.bar_w - 1);
            E.def[c] = 0;
            edit_apply();
        }
        break;
    }
    return UI_REQ_NONE;
}

/* rows of the editor; the optional ones go first when the pane is short */
enum { R_TITLE = 100, R_SAMPLE, R_GAP, R_PALLABEL, R_QUANT, R_QUANT2,
       R_SPEC, R_LEGEND1, R_LEGEND2 };

static uint32_t contrast(uint32_t c)
{
    int r = (int)((c >> 16) & 255), g = (int)((c >> 8) & 255),
        b = (int)(c & 255);

    return r * 299 + g * 587 + b * 114 > 128000 ? COLOR_RGB(0, 0, 0)
                                                : COLOR_RGB(255, 255, 255);
}

/* A swatch of colour c (w cells), with text on it in a readable colour. */
static void swatch(int x, int y, int w, uint32_t c, const char *text)
{
    style_t st = { COLOR_DEFAULT, c, 0 };

    cv_fill((rect_t){ x, y, w, 1 }, ' ', st);
    if (text) {
        st.fg = c == COLOR_DEFAULT ? COLOR_DEFAULT : contrast(c);
        cv_text(x, y, w, text, st);
    }
}

static void quant_line(char *buf, size_t n, int second)
{
    style_t st = edit_style();
    char a[32], b[32];
    const char *lv = theme_level() == LEVEL_256 ? "256 colors"
                   : theme_level() == LEVEL_16 ? "16 colors" : "8 colors";

    buf[0] = '\0';
    if (theme_level() == LEVEL_NONE) {
        if (!second)
            snprintf(buf, n, "No colors: only bold/dim/reverse");
        return;
    }
    if (theme_level() == LEVEL_TRUE)
        return;
    theme_quantize(st.fg, 1, st.bg == COLOR_DEFAULT, a, sizeof a);
    theme_quantize(st.bg, 0, 0, b, sizeof b);
    if (!second)
        snprintf(buf, n, "%s: fg %s", lv, a);
    else
        snprintf(buf, n, "%*s bg %s", (int)strlen(lv) + 1, "", b);
}

static void draw_field(rect_t p, int y, int f)
{
    int x = p.x + 1, w = p.w - 2, sel = E.field == f, c = field_color(f);
    style_t lab = theme_style(ROLE_LABEL), val = theme_style(ROLE_VALUE),
            dim = theme_style(ROLE_DIM), hi = theme_style(ROLE_SELECTION);
    char t[64];

    cv_text(p.x, y, 1, sel ? ">" : " ", lab);
    if (f == EF_FG || f == EF_BG) {
        int tw;

        if (E.hex && E.target == c)
            snprintf(t, sizeof t, "%-10s #%s_", c ? "Background" : "Foreground",
                     E.hexbuf);
        else if (E.def[c])
            snprintf(t, sizeof t, "%-10s default", c ? "Background"
                                                     : "Foreground");
        else
            snprintf(t, sizeof t, "%-10s #%02x%02x%02x", c ? "Background"
                     : "Foreground", E.rgb[c][0], E.rgb[c][1], E.rgb[c][2]);
        tw = cv_text(x, y, w, t, sel ? hi : val);
        if (!E.def[c] && w - tw - 2 >= 2)
            swatch(x + tw + 2, y, w - tw - 2 < 4 ? w - tw - 2 : 4,
                   COLOR_RGB(E.rgb[c][0], E.rgb[c][1], E.rgb[c][2]), NULL);
        return;
    }
    if (c >= 0) {
        int k = f - (c ? EF_BR : EF_FR), v = E.rgb[c][k];
        static const char NAMES[3] = { 'R', 'G', 'B' };
        style_t bar = { COLOR_RGB(k == 0 ? 255 : 0, k == 1 ? 200 : 0,
                                  k == 2 ? 255 : 0), COLOR_DEFAULT, 0 };
        style_t track = theme_style(ROLE_BAR_TRACK);

        snprintf(t, sizeof t, "  %c %3d", NAMES[k], v);
        cv_text(x, y, 8, t, sel ? hi : E.def[c] ? dim : val);
        EG.bar_x = x + 9;
        EG.bar_w = w - 9;
        if (EG.bar_w > 2)
            cv_bar(EG.bar_x, y, EG.bar_w, v / 255.0, bar, 0, &track);
        return;
    }
    if (f == EF_ATTR) {
        int i, ax = x;

        for (i = 0; i < 3; i++) {
            int on = (E.attr & ATTR_BITS[i]) != 0;

            snprintf(t, sizeof t, "[%s] %s", on ? "x" : " ", ATTR_NAMES[i]);
            EG.attr_x[i] = ax;
            ax += cv_text(ax, y, x + w - ax, t,
                          sel && E.attr_cur == i ? hi : on ? val : dim);
            ax += 1;
        }
        EG.attr_x[3] = ax;
        return;
    }
    /* palette */
    {
        int sw = w / NPALETTE, i;

        if (sw > 3)
            sw = 3;
        if (sw < 1)
            sw = 1;
        EG.pal_x = x;
        EG.pal_sw = sw;
        for (i = 0; i < NPALETTE && x + (i + 1) * sw <= p.x + p.w; i++) {
            const char *mark = sel && E.pal_cur == i
                             ? (sw >= 2 ? "[]" : "*") : NULL;

            swatch(x + i * sw, y, sw, 0x01000000u | PALETTE[i], mark);
        }
    }
}

static void draw_editor(rect_t p, int y0, int avail)
{
    int rows[EROWS_MAX], n = 0, i, f, x = p.x + 1, w = p.w - 2;
    char t[96];
    style_t lab = theme_style(ROLE_LABEL), dim = theme_style(ROLE_DIM);
    int optional[] = { R_LEGEND2, R_LEGEND1, R_SPEC, R_PALLABEL, R_GAP,
                       R_QUANT2, R_QUANT, R_SAMPLE };
    int lowc = theme_level() != LEVEL_TRUE;

    /* every row, top to bottom */
    rows[n++] = R_TITLE;
    rows[n++] = R_SAMPLE;
    for (f = EF_FG; f <= EF_ATTR; f++)
        rows[n++] = f;
    rows[n++] = R_PALLABEL;
    rows[n++] = EF_PAL;
    if (lowc) {
        rows[n++] = R_QUANT;
        if (theme_level() != LEVEL_NONE && !E.def[1])
            rows[n++] = R_QUANT2;
    }
    rows[n++] = R_SPEC;
    rows[n++] = R_GAP;
    rows[n++] = R_LEGEND1;
    rows[n++] = R_LEGEND2;

    /* drop the optional rows until they fit */
    for (i = 0; i < (int)(sizeof optional / sizeof optional[0]) && n > avail;
         i++) {
        int k, j = 0;

        for (k = 0; k < n; k++)
            if (rows[k] != optional[i])
                rows[j++] = rows[k];
        n = j;
    }
    /* still too many: a window of fields around the selected one */
    if (n > avail && avail >= 2) {
        int keep = avail - 1, first = E.field - keep / 2, k, j = 1;

        if (first < 0)
            first = 0;
        if (first > EF_COUNT - keep)
            first = EF_COUNT - keep;
        for (k = 1; k < n; k++)
            if (rows[k] >= first && rows[k] < first + keep)
                rows[j++] = rows[k];
        n = j;
    }
    if (n > avail)
        n = avail;

    EG.y0 = y0;
    EG.n = avail < EROWS_MAX ? avail : EROWS_MAX;
    EG.bar_w = EG.pal_sw = 0;
    for (i = 0; i < EG.n; i++)
        EG.kind[i] = -1;
    for (i = 0; i < n; i++) {
        int r = rows[i], y = y0 + i;

        /* the legend sits at the bottom of the pane */
        if (r == R_LEGEND1 || r == R_LEGEND2)
            y = y0 + avail - (n - i);
        if (y - y0 < EG.n)
            EG.kind[y - y0] = (signed char)(r < EF_COUNT ? r : -1);
        if (r < EF_COUNT) {
            draw_field(p, y, r);
            continue;
        }
        switch (r) {
        case R_TITLE:
            snprintf(t, sizeof t, "%s%s", theme_role_name(E.role),
                     theme_role_custom(E.role) ? "  (custom)" : "  (theme)");
            cv_text(x, y, w, t, lab);
            break;
        case R_SAMPLE:
            {
                style_t st = theme_style(E.role);

                cv_fill((rect_t){ x, y, w, 1 }, ' ', st);
                cv_text(x + 1, y, w - 1, "Sample text 42%", st);
            }
            break;
        case R_PALLABEL:
            snprintf(t, sizeof t, "Palette (Space: %s)",
                     E.target ? "background" : "foreground");
            cv_text(x, y, w, t, dim);
            break;
        case R_QUANT: case R_QUANT2:
            quant_line(t, sizeof t, r == R_QUANT2);
            cv_text(x, y, w, t, dim);
            break;
        case R_SPEC:
            {
                char spec[48];

                theme_spec_format(edit_style(), spec, sizeof spec);
                snprintf(t, sizeof t, "= %s", spec);
                cv_text(x, y, w, t, dim);
            }
            break;
        case R_LEGEND1:
            cv_text(x, y, w, "Enter ok  Esc cancel  x theme", dim);
            break;
        case R_LEGEND2:
            cv_text(x, y, w, "<- -> 1  [ ] 16  # hex  b d r", dim);
            break;
        default:
            break;
        }
    }
}


/* ------------------------------------------------------------------ */

/* Read the profile names again if something changed; with sel_active,
 * select the active profile's row. */
static void load_profiles(int sel_active)
{
    int i;

    if (g_pstale) {
        g_npnames = profile_list(g_pnames, PROFILE_LIST_MAX);
        g_pstale = 0;
        sel_active = 1;
    }
    if (sel_active) {
        g_sel[TAB_PROFILES] = 0;
        for (i = 0; i < g_npnames; i++)
            if (strcmp(g_pnames[i], profile_active()) == 0)
                g_sel[TAB_PROFILES] = i + 1;
    }
    if (g_sel[TAB_PROFILES] > g_npnames)
        g_sel[TAB_PROFILES] = g_npnames;
}

void setup_profiles_changed(void)
{
    g_pstale = 1;
}

void setup_open(void)
{
    int i;

    g_open = 1;
    g_sub = SUB_NONE;
    g_pstale = 1;
    /* the Colors list starts on the theme in use */
    if (g_sel[TAB_COLORS] < theme_count())
        for (i = 0; i < theme_count(); i++)
            if (strcmp(theme_name_at(i), theme_name()) == 0)
                g_sel[TAB_COLORS] = i;
}

void setup_close(void)
{
    /* closing with the colour editor open is a cancel, as Esc */
    if (E.open)
        edit_close(0);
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
    if (E.open)
        return KCTX_SETUP_COLOR;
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
    case TAB_COLORS:  return theme_count() + ROLE_COUNT;
    case TAB_PROFILES: load_profiles(0); return 1 + g_npnames;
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

/* The selected profile name, "" on the (none) row. */
static const char *sel_profile(void)
{
    int i;

    load_profiles(0);
    i = g_sel[TAB_PROFILES] - 1;
    return i >= 0 && i < g_npnames ? g_pnames[i] : "";
}

static int profiles_action(const snapshot_t *s, int action, double *delay)
{
    char name[PROFILE_NAME_MAX];
    int r;

    snprintf(name, sizeof name, "%s", sel_profile());
    switch (action) {
    case A_S_TOGGLE:
        r = ui_profile_switch(s, name, delay);
        load_profiles(1);
        return r;
    case A_S_P_NEW:
        g_pname[g_pname_len = 0] = '\0';
        g_sub = SUB_NAME;
        break;
    case A_S_P_SAVE:
        if (!name[0])
            ui_message("(none) is mtoprc itself: W saves the changes there");
        else
            ui_profile_ask_save(name);
        break;
    case A_S_REMOVE:
        if (!name[0])
            ui_message("select a profile to delete");
        else
            ui_profile_ask_delete(name);
        break;
    default:
        break;
    }
    return UI_REQ_NONE;
}

static int tab_action(const snapshot_t *s, int action, double *delay)
{
    switch (g_tab) {
    case TAB_LAYOUT:
        return layout_action(action);
    case TAB_COLUMNS:
        return columns_action(action);
    case TAB_COLORS:
        {
            int sel = g_sel[TAB_COLORS], role = sel - theme_count();

            if (action == A_S_TOGGLE && role < 0)
                set_theme(sel);
            else if (action == A_S_TOGGLE)
                edit_open(role);
            else if (action == A_S_REMOVE && role >= 0) {
                if (theme_role_custom(role)) {
                    theme_role_reset(role);
                    ui_message("%s: the theme's colours (W saves)",
                               theme_role_name(role));
                } else {
                    ui_message("%s already has the theme's colours",
                               theme_role_name(role));
                }
            }
        }
        return UI_REQ_NONE;
    case TAB_PROFILES:
        return profiles_action(s, action, delay);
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
    if (g_sub == SUB_NAME) {
        if (b && b->action == A_S_ACCEPT && key != ' ') {
            g_sub = SUB_NONE;
            if (g_pname_len == 0)
                ui_message("no name typed: nothing saved");
            else
                ui_profile_ask_save(g_pname);
            return UI_REQ_NONE;
        }
        if ((key == 127 || key == 8) && g_pname_len > 0)
            g_pname[--g_pname_len] = '\0';
        else if (key == 0x15)
            g_pname[g_pname_len = 0] = '\0';
        else if (((key >= 'a' && key <= 'z') || (key >= 'A' && key <= 'Z') ||
                  (key >= '0' && key <= '9') || key == '_' || key == '-' ||
                  (key == '.' && g_pname_len > 0)) &&
                 g_pname_len + 1 < (int)sizeof g_pname) {
            g_pname[g_pname_len++] = (char)key;
            g_pname[g_pname_len] = '\0';
        }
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

    if (E.open)
        return edit_key(key);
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
    return UI_REQ_NONE;
}

/* ------------------------------------------------------------------ */
/* mouse                                                               */
/* ------------------------------------------------------------------ */

int setup_mouse(const snapshot_t *s, const term_mouse_t *m, double *delay)
{
    int wheel = m->button == MOUSE_WHEEL_UP || m->button == MOUSE_WHEEL_DOWN;
    int row, i;

    if (E.open)
        return edit_mouse(m);
    if (wheel) {
        move_sel(m->button == MOUSE_WHEEL_UP ? -3 : 3);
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
        if (g_sub == SUB_SIZE || g_sub == SUB_NAME)
            return UI_REQ_NONE;
        if (row >= 0 && row < g_nchoice) {
            g_csel = row;
            return choice_accept();
        }
        return UI_REQ_NONE;
    }
    if (g_tab == TAB_COLORS) {
        if (row >= 0 && row < theme_count()) {
            set_theme(row);
        } else if (m->y >= g_role_y && m->y < g_role_y + g_role_rows) {
            int i = theme_count() + g_role_scroll + m->y - g_role_y;

            if (i < theme_count() + ROLE_COUNT) {
                /* a click on the selected role opens it */
                if (g_sel[TAB_COLORS] == i)
                    return tab_action(s, A_S_TOGGLE, delay);
                g_sel[TAB_COLORS] = i;
            }
        }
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
    if (g_tab == TAB_PROFILES) {
        int again = g_sel[g_tab] == row;

        g_sel[g_tab] = row;
        /* a click on the selected profile switches to it */
        return again ? profiles_action(s, A_S_TOGGLE, delay) : UI_REQ_NONE;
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
    int i, r, nt = theme_count(), sel = g_sel[TAB_COLORS];

    g_list_first = 0;
    g_role_rows = 0;
    for (i = 0; i < nt && i < rows; i++) {
        char line[64];
        int cur = strcmp(theme_name_at(i), theme_name()) == 0;

        snprintf(line, sizeof line, "(%s) %s", cur ? "*" : " ",
                 theme_name_at(i));
        draw_row(p, y + i, i == sel, line, theme_style(ROLE_VALUE));
    }
    y += nt;
    rows -= nt;
    if (rows < 2)
        return;
    {
        char head[64];

        snprintf(head, sizeof head, " roles, Enter edits (%d custom) ",
                 theme_overrides());
        cv_hline(p.x, y, p.w, theme_style(ROLE_BORDER));
        cv_text(p.x + 1, y, p.w - 2, head, theme_style(ROLE_DIM));
    }
    y++;
    rows--;
    /* keep the selected role in sight */
    if (sel >= nt)
        scroll_for(&g_role_scroll, sel - nt, ROLE_COUNT, rows);
    if (g_role_scroll > ROLE_COUNT - rows)
        g_role_scroll = ROLE_COUNT - rows;
    if (g_role_scroll < 0)
        g_role_scroll = 0;
    g_role_y = y;
    g_role_rows = rows;
    for (i = 0; i < rows && g_role_scroll + i < ROLE_COUNT; i++) {
        char name[40];
        int on;

        r = g_role_scroll + i;
        on = sel == nt + r;
        snprintf(name, sizeof name, "%c%s", theme_role_custom(r) ? '*' : ' ',
                 theme_role_name(r));
        if (on)
            cv_fill((rect_t){ p.x, y + i, 16, 1 }, ' ',
                    theme_style(ROLE_SELECTION));
        cv_text(p.x, y + i, 16, name,
                theme_style(on ? ROLE_SELECTION : theme_role_custom(r)
                            ? ROLE_VALUE : ROLE_DIM));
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

static void draw_profiles_tab(rect_t p, int y, int rows)
{
    int n, first, i;
    const char *act = profile_active();

    load_profiles(0);
    n = 1 + g_npnames;
    first = scroll_for(&g_scroll[TAB_PROFILES], g_sel[TAB_PROFILES], n, rows);
    g_list_first = first;
    for (i = 0; i < rows && first + i < n; i++) {
        int k = first + i, cur;
        char line[64];

        if (k == 0) {
            cur = !act[0];
            snprintf(line, sizeof line, "(%s) (none)  mtoprc only",
                     cur ? "*" : " ");
        } else {
            cur = strcmp(g_pnames[k - 1], act) == 0;
            snprintf(line, sizeof line, "(%s) %s", cur ? "*" : " ",
                     g_pnames[k - 1]);
        }
        draw_row(p, y + i, k == g_sel[TAB_PROFILES], line,
                 theme_style(cur ? ROLE_VALUE : ROLE_DEFAULT));
    }
    if (g_npnames == 0 && rows >= 3)
        cv_text(p.x + 1, y + 2, p.w - 2, "No saved profiles yet: n saves one",
                theme_style(ROLE_DIM));
}

static void draw_chooser(rect_t p, int y, int rows)
{
    int first, i;
    const char *title = g_sub == SUB_NAME ? "Name of the new profile:"
                      : g_sub == SUB_PRESET ? "Load which layout?"
                      : g_sub == SUB_METRIC ? "Which metric?"
                      : g_op == OP_REPLACE ? "Change the panel to:"
                      : g_op == OP_SPLIT_V ? "New panel below:"
                      : "New panel to the right:";

    cv_text(p.x + 1, y, p.w - 2, title, theme_style(ROLE_LABEL));
    y++;
    rows--;
    if (g_sub == SUB_NAME) {
        char line[64];

        g_list_first = 0;
        snprintf(line, sizeof line, "%s_", g_pname);
        cv_text(p.x + 1, y, p.w - 2, line, theme_style(ROLE_SELECTION));
        cv_text(p.x + 1, y + 2, p.w - 2, "letters, digits . _ - (32 max)",
                theme_style(ROLE_DIM));
        cv_text(p.x + 1, y + 3, p.w - 2, "Enter saves, Esc cancels",
                theme_style(ROLE_DIM));
        return;
    }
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
        { "Enter use the theme / edit role",
          "x role back to the theme",
          "* custom: color.<role> in mtoprc" },
        { "Space toggle  + - delay", "", "" },
        { "Enter switch  n save as new",
          "o overwrite  Del delete",
          "Guard rules never change" },
    };
    const char *const *names;
    int x, i, y, rows, legend = 3;

    (void)s;
    g_pane = p;
    cv_fill(p, ' ', theme_style(ROLE_DEFAULT));
    if (p.w < 10 || p.h < 6)
        return;

    /* tabs: the long names when they fit */
    {
        int need = 0;

        for (i = 0; i < NTABS; i++)
            need += cv_text_width(TAB_NAMES[i]) + 2;
        names = need <= p.w ? TAB_NAMES : TAB_SHORT;
    }
    x = p.x;
    for (i = 0; i < NTABS; i++) {
        char t[16];

        snprintf(t, sizeof t, " %s ", names[i]);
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
    if (E.open) {
        draw_editor(p, y, p.h - 2);
        return;
    } else if (g_sub != SUB_NONE)
        draw_chooser(p, y, rows);
    else if (g_tab == TAB_LAYOUT)
        draw_layout_tab(p, y, rows);
    else if (g_tab == TAB_COLUMNS)
        draw_columns_tab(p, y, rows);
    else if (g_tab == TAB_COLORS)
        draw_colors_tab(p, y, rows);
    else if (g_tab == TAB_PROFILES)
        draw_profiles_tab(p, y, rows);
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
