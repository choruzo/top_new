/*
 * theme.c - colour level detection, the built-in themes (dark, light,
 * high-contrast), color.<role> overrides and colour quantization.
 */
#include "theme.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"

static int g_level = LEVEL_NONE;

typedef struct {
    uint32_t fg, bg;
    uint8_t attr;       /* attributes at any level            */
    uint8_t mono;       /* attributes used instead of colours */
} role_def_t;

#define C COLOR_RGB
#define D COLOR_DEFAULT

/* The default dark theme. Backgrounds stay at the terminal default except
 * for highlighted rows, so it sits on top of whatever the user has. The
 * mono column (what is used without colours) is shared by every theme. */
static const role_def_t DARK[ROLE_COUNT] = {
    [ROLE_DEFAULT]       = { D,                 D,                 0, 0 },
    [ROLE_DIM]           = { C(0x7f, 0x84, 0x8e), D,               0, 0 },
    [ROLE_LABEL]         = { C(0x61, 0xaf, 0xef), D,               0, 0 },
    /* plain figures and titles use the terminal's own foreground (bold),
     * so they stay readable on a light background too */
    [ROLE_VALUE]         = { D,                 D,        ATTR_BOLD, 0 },
    [ROLE_BORDER]        = { C(0x5c, 0x63, 0x70), D,               0, 0 },
    [ROLE_BORDER_FOCUS]  = { C(0x56, 0xb6, 0xc2), D,      ATTR_BOLD, 0 },
    [ROLE_TITLE]         = { D,                 D,        ATTR_BOLD, 0 },
    [ROLE_TITLE_FOCUS]   = { C(0x1e, 0x22, 0x2a), C(0x56, 0xb6, 0xc2), ATTR_BOLD,
                             ATTR_REVERSE },
    [ROLE_COL_HEADER]    = { C(0x1e, 0x22, 0x2a), C(0x98, 0xc3, 0x79), 0,
                             ATTR_REVERSE },
    [ROLE_COL_SORTED]    = { C(0x1e, 0x22, 0x2a), C(0x56, 0xb6, 0xc2), ATTR_BOLD,
                             ATTR_REVERSE },
    [ROLE_SELECTION]     = { C(0x1e, 0x22, 0x2a), C(0x61, 0xaf, 0xef), 0,
                             ATTR_REVERSE },
    [ROLE_SELECTION_DIM] = { C(0xe6, 0xe6, 0xe6), C(0x3e, 0x44, 0x51), 0,
                             ATTR_REVERSE },
    [ROLE_STATUS]        = { C(0xab, 0xb2, 0xbf), C(0x2c, 0x31, 0x3a), 0,
                             ATTR_REVERSE },
    [ROLE_STATUS_KEY]    = { C(0x56, 0xb6, 0xc2), C(0x2c, 0x31, 0x3a), ATTR_BOLD,
                             ATTR_REVERSE },
    [ROLE_ALERT]         = { C(0x1e, 0x22, 0x2a), C(0xe0, 0x6c, 0x75), ATTR_BOLD,
                             ATTR_REVERSE },
    [ROLE_CPU_LOW]       = { C(0x98, 0xc3, 0x79), D,               0, 0 },
    [ROLE_CPU_MID]       = { C(0xe5, 0xc0, 0x7b), D,               0, 0 },
    [ROLE_CPU_HIGH]      = { C(0xe0, 0x6c, 0x75), D,      ATTR_BOLD, ATTR_BOLD },
    [ROLE_MEM_USED]      = { C(0x98, 0xc3, 0x79), D,               0, 0 },
    [ROLE_MEM_CACHE]     = { C(0xe5, 0xc0, 0x7b), D,               0, 0 },
    [ROLE_SWAP]          = { C(0xe0, 0x6c, 0x75), D,               0, 0 },
    [ROLE_BAR_TRACK]     = { D,                 C(0x2c, 0x31, 0x3a), 0, 0 },
    [ROLE_STATE_RUN]     = { C(0x98, 0xc3, 0x79), D,      ATTR_BOLD, ATTR_BOLD },
    [ROLE_STATE_BAD]     = { C(0xe0, 0x6c, 0x75), D,      ATTR_BOLD, ATTR_BOLD },
    [ROLE_STATE_STOP]    = { C(0xc6, 0x78, 0xdd), D,               0, 0 },
    [ROLE_MARK]          = { C(0xe5, 0xc0, 0x7b), D,      ATTR_BOLD, ATTR_BOLD },
    [ROLE_WATCHED]       = { C(0x56, 0xb6, 0xc2), D,      ATTR_BOLD, ATTR_BOLD },
    [ROLE_TREE]          = { C(0x5c, 0x63, 0x70), D,               0, 0 },
    [ROLE_GUARD_ARMED]   = { C(0x98, 0xc3, 0x79), D,      ATTR_BOLD, ATTR_BOLD },
    [ROLE_GUARD_PENDING] = { C(0x1e, 0x22, 0x2a), C(0xe5, 0xc0, 0x7b), ATTR_BOLD,
                             ATTR_REVERSE },
    [ROLE_GUARD_FIRED]   = { C(0x1e, 0x22, 0x2a), C(0xe0, 0x6c, 0x75), ATTR_BOLD,
                             ATTR_REVERSE | ATTR_BOLD },
    [ROLE_RX]            = { C(0x61, 0xaf, 0xef), D,               0, 0 },
    [ROLE_TX]            = { C(0xc6, 0x78, 0xdd), D,               0, 0 },
    [ROLE_GRAPH]         = { C(0x56, 0xb6, 0xc2), D,               0, 0 },
    [ROLE_LINK_UP]       = { C(0x98, 0xc3, 0x79), D,      ATTR_BOLD, ATTR_BOLD },
    [ROLE_LINK_DOWN]     = { C(0xe0, 0x6c, 0x75), D,               0, ATTR_DIM },
};

/* For light terminal backgrounds: dark text, saturated but darker hues so
 * they read on white, coloured bars and highlights with white text. */
static const role_def_t LIGHT[ROLE_COUNT] = {
    [ROLE_DEFAULT]       = { D,                 D,                 0, 0 },
    [ROLE_DIM]           = { C(0x6e, 0x77, 0x81), D,               0, 0 },
    [ROLE_LABEL]         = { C(0x05, 0x50, 0xae), D,               0, 0 },
    [ROLE_VALUE]         = { C(0x1f, 0x23, 0x28), D,      ATTR_BOLD, 0 },
    [ROLE_BORDER]        = { C(0x8c, 0x95, 0x9f), D,               0, 0 },
    [ROLE_BORDER_FOCUS]  = { C(0x09, 0x69, 0xda), D,      ATTR_BOLD, 0 },
    [ROLE_TITLE]         = { C(0x42, 0x4a, 0x53), D,      ATTR_BOLD, 0 },
    [ROLE_TITLE_FOCUS]   = { C(0xff, 0xff, 0xff), C(0x09, 0x69, 0xda), ATTR_BOLD, 0 },
    [ROLE_COL_HEADER]    = { C(0x1f, 0x23, 0x28), C(0xb4, 0xe2, 0xbd), 0, 0 },
    [ROLE_COL_SORTED]    = { C(0xff, 0xff, 0xff), C(0x09, 0x69, 0xda), ATTR_BOLD, 0 },
    [ROLE_SELECTION]     = { C(0xff, 0xff, 0xff), C(0x09, 0x69, 0xda), 0, 0 },
    [ROLE_SELECTION_DIM] = { C(0x1f, 0x23, 0x28), C(0xd0, 0xd7, 0xde), 0, 0 },
    [ROLE_STATUS]        = { C(0x24, 0x29, 0x2f), C(0xe1, 0xe5, 0xea), 0, 0 },
    [ROLE_STATUS_KEY]    = { C(0x05, 0x50, 0xae), C(0xe1, 0xe5, 0xea), ATTR_BOLD, 0 },
    [ROLE_ALERT]         = { C(0xff, 0xff, 0xff), C(0xcf, 0x22, 0x2e), ATTR_BOLD, 0 },
    [ROLE_CPU_LOW]       = { C(0x1a, 0x7f, 0x37), D,               0, 0 },
    [ROLE_CPU_MID]       = { C(0xa0, 0x6a, 0x00), D,               0, 0 },
    [ROLE_CPU_HIGH]      = { C(0xcf, 0x22, 0x2e), D,      ATTR_BOLD, 0 },
    [ROLE_MEM_USED]      = { C(0x1a, 0x7f, 0x37), D,               0, 0 },
    [ROLE_MEM_CACHE]     = { C(0xa0, 0x6a, 0x00), D,               0, 0 },
    [ROLE_SWAP]          = { C(0xcf, 0x22, 0x2e), D,               0, 0 },
    [ROLE_BAR_TRACK]     = { D,                 C(0xe1, 0xe5, 0xea), 0, 0 },
    [ROLE_STATE_RUN]     = { C(0x1a, 0x7f, 0x37), D,      ATTR_BOLD, 0 },
    [ROLE_STATE_BAD]     = { C(0xcf, 0x22, 0x2e), D,      ATTR_BOLD, 0 },
    [ROLE_STATE_STOP]    = { C(0x82, 0x50, 0xdf), D,               0, 0 },
    [ROLE_MARK]          = { C(0xa0, 0x6a, 0x00), D,      ATTR_BOLD, 0 },
    [ROLE_WATCHED]       = { C(0x09, 0x69, 0xda), D,      ATTR_BOLD, 0 },
    [ROLE_TREE]          = { C(0x8c, 0x95, 0x9f), D,               0, 0 },
    [ROLE_GUARD_ARMED]   = { C(0x1a, 0x7f, 0x37), D,      ATTR_BOLD, 0 },
    [ROLE_GUARD_PENDING] = { C(0x1f, 0x23, 0x28), C(0xf2, 0xc9, 0x4c), ATTR_BOLD, 0 },
    [ROLE_GUARD_FIRED]   = { C(0xff, 0xff, 0xff), C(0xcf, 0x22, 0x2e), ATTR_BOLD, 0 },
    [ROLE_RX]            = { C(0x09, 0x69, 0xda), D,               0, 0 },
    [ROLE_TX]            = { C(0x82, 0x50, 0xdf), D,               0, 0 },
    [ROLE_GRAPH]         = { C(0x0a, 0x7e, 0xa4), D,               0, 0 },
    [ROLE_LINK_UP]       = { C(0x1a, 0x7f, 0x37), D,      ATTR_BOLD, 0 },
    [ROLE_LINK_DOWN]     = { C(0xcf, 0x22, 0x2e), D,               0, 0 },
};

/* High contrast (for dark backgrounds): pure, bright colours, bold text
 * and solid highlight bars, readable on poor screens and projectors. */
static const role_def_t CONTRAST[ROLE_COUNT] = {
    [ROLE_DEFAULT]       = { D,                 D,                 0, 0 },
    [ROLE_DIM]           = { C(0xc0, 0xc0, 0xc0), D,               0, 0 },
    [ROLE_LABEL]         = { C(0x00, 0xff, 0xff), D,      ATTR_BOLD, 0 },
    [ROLE_VALUE]         = { C(0xff, 0xff, 0xff), D,      ATTR_BOLD, 0 },
    [ROLE_BORDER]        = { C(0xff, 0xff, 0xff), D,               0, 0 },
    [ROLE_BORDER_FOCUS]  = { C(0xff, 0xff, 0x00), D,      ATTR_BOLD, 0 },
    [ROLE_TITLE]         = { C(0xff, 0xff, 0xff), D,      ATTR_BOLD, 0 },
    [ROLE_TITLE_FOCUS]   = { C(0x00, 0x00, 0x00), C(0xff, 0xff, 0x00), ATTR_BOLD, 0 },
    [ROLE_COL_HEADER]    = { C(0x00, 0x00, 0x00), C(0xff, 0xff, 0xff), ATTR_BOLD, 0 },
    [ROLE_COL_SORTED]    = { C(0x00, 0x00, 0x00), C(0x00, 0xff, 0xff), ATTR_BOLD, 0 },
    [ROLE_SELECTION]     = { C(0x00, 0x00, 0x00), C(0xff, 0xff, 0x00), ATTR_BOLD, 0 },
    [ROLE_SELECTION_DIM] = { C(0x00, 0x00, 0x00), C(0xc0, 0xc0, 0xc0), 0, 0 },
    [ROLE_STATUS]        = { C(0x00, 0x00, 0x00), C(0xff, 0xff, 0xff), 0, 0 },
    [ROLE_STATUS_KEY]    = { C(0x00, 0x00, 0xc0), C(0xff, 0xff, 0xff), ATTR_BOLD, 0 },
    [ROLE_ALERT]         = { C(0xff, 0xff, 0xff), C(0xff, 0x00, 0x00), ATTR_BOLD, 0 },
    [ROLE_CPU_LOW]       = { C(0x00, 0xff, 0x00), D,               0, 0 },
    [ROLE_CPU_MID]       = { C(0xff, 0xff, 0x00), D,      ATTR_BOLD, 0 },
    [ROLE_CPU_HIGH]      = { C(0xff, 0x00, 0x00), D,      ATTR_BOLD, 0 },
    [ROLE_MEM_USED]      = { C(0x00, 0xff, 0x00), D,               0, 0 },
    [ROLE_MEM_CACHE]     = { C(0xff, 0xff, 0x00), D,               0, 0 },
    [ROLE_SWAP]          = { C(0xff, 0x00, 0x00), D,               0, 0 },
    [ROLE_BAR_TRACK]     = { D,                 C(0x40, 0x40, 0x40), 0, 0 },
    [ROLE_STATE_RUN]     = { C(0x00, 0xff, 0x00), D,      ATTR_BOLD, 0 },
    [ROLE_STATE_BAD]     = { C(0xff, 0x00, 0x00), D,      ATTR_BOLD, 0 },
    [ROLE_STATE_STOP]    = { C(0xff, 0x00, 0xff), D,      ATTR_BOLD, 0 },
    [ROLE_MARK]          = { C(0xff, 0xff, 0x00), D,      ATTR_BOLD, 0 },
    [ROLE_WATCHED]       = { C(0x00, 0xff, 0xff), D,      ATTR_BOLD, 0 },
    [ROLE_TREE]          = { C(0xc0, 0xc0, 0xc0), D,               0, 0 },
    [ROLE_GUARD_ARMED]   = { C(0x00, 0xff, 0x00), D,      ATTR_BOLD, 0 },
    [ROLE_GUARD_PENDING] = { C(0x00, 0x00, 0x00), C(0xff, 0xff, 0x00), ATTR_BOLD, 0 },
    [ROLE_GUARD_FIRED]   = { C(0xff, 0xff, 0xff), C(0xff, 0x00, 0x00), ATTR_BOLD, 0 },
    [ROLE_RX]            = { C(0x00, 0xff, 0xff), D,               0, 0 },
    [ROLE_TX]            = { C(0xff, 0x00, 0xff), D,               0, 0 },
    [ROLE_GRAPH]         = { C(0x00, 0xff, 0xff), D,               0, 0 },
    [ROLE_LINK_UP]       = { C(0x00, 0xff, 0x00), D,      ATTR_BOLD, 0 },
    [ROLE_LINK_DOWN]     = { C(0xff, 0x00, 0x00), D,      ATTR_BOLD, 0 },
};

#undef C
#undef D

static const struct {
    const char *name;
    const role_def_t *roles;
    int light;          /* meant for a light background (16/8 colours) */
} THEMES[] = {
    { "dark",          DARK,     0 },
    { "light",         LIGHT,    1 },
    { "high-contrast", CONTRAST, 0 },
};
#define NTHEMES ((int)(sizeof THEMES / sizeof THEMES[0]))

/* Stable lowercase names of the roles, as used by color.<role> lines. */
static const char *const ROLE_NAMES[ROLE_COUNT] = {
    [ROLE_DEFAULT] = "default",         [ROLE_DIM] = "dim",
    [ROLE_LABEL] = "label",             [ROLE_VALUE] = "value",
    [ROLE_BORDER] = "border",           [ROLE_BORDER_FOCUS] = "border_focus",
    [ROLE_TITLE] = "title",             [ROLE_TITLE_FOCUS] = "title_focus",
    [ROLE_COL_HEADER] = "col_header",   [ROLE_COL_SORTED] = "col_sorted",
    [ROLE_SELECTION] = "selection",     [ROLE_SELECTION_DIM] = "selection_dim",
    [ROLE_STATUS] = "status",           [ROLE_STATUS_KEY] = "status_key",
    [ROLE_ALERT] = "alert",             [ROLE_CPU_LOW] = "cpu_low",
    [ROLE_CPU_MID] = "cpu_mid",         [ROLE_CPU_HIGH] = "cpu_high",
    [ROLE_MEM_USED] = "mem_used",       [ROLE_MEM_CACHE] = "mem_cache",
    [ROLE_SWAP] = "swap",               [ROLE_BAR_TRACK] = "bar_track",
    [ROLE_STATE_RUN] = "state_run",     [ROLE_STATE_BAD] = "state_bad",
    [ROLE_STATE_STOP] = "state_stop",   [ROLE_MARK] = "mark",
    [ROLE_WATCHED] = "watched",         [ROLE_TREE] = "tree",
    [ROLE_GUARD_ARMED] = "guard_armed", [ROLE_GUARD_PENDING] = "guard_pending",
    [ROLE_GUARD_FIRED] = "guard_fired", [ROLE_RX] = "rx",
    [ROLE_TX] = "tx",                   [ROLE_GRAPH] = "graph",
    [ROLE_LINK_UP] = "link_up",         [ROLE_LINK_DOWN] = "link_down",
};

/* The active table: the theme plus the color.<role> overrides. */
static role_def_t g_cur[ROLE_COUNT];
static int g_theme;
static struct {
    int role;
    role_def_t def;
    int has_attr;       /* the spec named attributes (also for mono) */
} g_over[ROLE_COUNT];
static int g_nover;

/* Gradient stops for bars: the theme's cpu_low, cpu_mid and cpu_high. */
static uint32_t GRAD[3];

static int g_built;

static void rebuild(void)
{
    int i;

    g_built = 1;
    memcpy(g_cur, THEMES[g_theme].roles, sizeof g_cur);
    for (i = 0; i < ROLE_COUNT; i++)
        g_cur[i].mono = DARK[i].mono;
    for (i = 0; i < g_nover; i++) {
        role_def_t *d = &g_cur[g_over[i].role];
        uint8_t mono = d->mono;

        *d = g_over[i].def;
        d->mono = g_over[i].has_attr ? g_over[i].def.attr : mono;
    }
    GRAD[0] = g_cur[ROLE_CPU_LOW].fg ? g_cur[ROLE_CPU_LOW].fg : DARK[ROLE_CPU_LOW].fg;
    GRAD[1] = g_cur[ROLE_CPU_MID].fg ? g_cur[ROLE_CPU_MID].fg : DARK[ROLE_CPU_MID].fg;
    GRAD[2] = g_cur[ROLE_CPU_HIGH].fg ? g_cur[ROLE_CPU_HIGH].fg : DARK[ROLE_CPU_HIGH].fg;
}

int theme_set(const char *name)
{
    int i;

    if (!name || !*name)
        name = "dark";
    for (i = 0; i < NTHEMES; i++)
        if (strcmp(THEMES[i].name, name) == 0) {
            g_theme = i;
            rebuild();
            return 0;
        }
    return -1;
}

const char *theme_name(void)
{
    return THEMES[g_theme].name;
}

int theme_count(void)
{
    return NTHEMES;
}

const char *theme_name_at(int i)
{
    return i >= 0 && i < NTHEMES ? THEMES[i].name : NULL;
}

const char *theme_names(void)
{
    return "dark light high-contrast";
}

const char *theme_role_name(int role)
{
    return role >= 0 && role < ROLE_COUNT ? ROLE_NAMES[role] : NULL;
}

int theme_role_find(const char *name)
{
    int i;

    for (i = 0; i < ROLE_COUNT; i++)
        if (strcmp(ROLE_NAMES[i], name) == 0)
            return i;
    return -1;
}

/* "#rrggbb" or "default" (n bytes). */
static int parse_color(const char *s, size_t n, uint32_t *out)
{
    unsigned v = 0;
    size_t i;

    if (n == 7 && strncmp(s, "default", 7) == 0) {
        *out = COLOR_DEFAULT;
        return 0;
    }
    if (n != 7 || s[0] != '#')
        return -1;
    for (i = 1; i < 7; i++) {
        int c = (unsigned char)s[i], d;

        if (c >= '0' && c <= '9')       d = c - '0';
        else if (c >= 'a' && c <= 'f')  d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F')  d = c - 'A' + 10;
        else return -1;
        v = v * 16 + (unsigned)d;
    }
    *out = 0x01000000u | v;
    return 0;
}

static int parse_spec(const char *spec, role_def_t *d, int *has_attr)
{
    const char *p = spec;
    int word = 0, want_bg = 0, have_bg = 0;

    memset(d, 0, sizeof *d);
    *has_attr = 0;
    for (;;) {
        const char *w;
        size_t n;

        while (*p == ' ' || *p == '\t')
            p++;
        if (!*p)
            break;
        w = p;
        while (*p && *p != ' ' && *p != '\t')
            p++;
        n = (size_t)(p - w);
        if (want_bg) {
            if (parse_color(w, n, &d->bg) < 0)
                return -1;
            want_bg = 0;
            have_bg = 1;
        } else if (word == 0 && parse_color(w, n, &d->fg) == 0) {
            /* the foreground */
        } else if (n == 2 && strncmp(w, "on", 2) == 0 && !have_bg &&
                   !*has_attr) {
            want_bg = 1;
        } else if (n == 4 && strncmp(w, "bold", 4) == 0) {
            d->attr |= ATTR_BOLD;
            *has_attr = 1;
        } else if (n == 3 && strncmp(w, "dim", 3) == 0) {
            d->attr |= ATTR_DIM;
            *has_attr = 1;
        } else if (n == 7 && strncmp(w, "reverse", 7) == 0) {
            d->attr |= ATTR_REVERSE;
            *has_attr = 1;
        } else {
            return -1;
        }
        word++;
    }
    return word == 0 || want_bg ? -1 : 0;
}

int theme_override(const char *role, const char *spec, char *err, size_t n)
{
    role_def_t d;
    int r = theme_role_find(role), has_attr, i;

    if (r < 0) {
        char known[512];
        size_t k = 0;

        known[0] = '\0';
        for (i = 0; i < ROLE_COUNT && k < sizeof known; i++)
            k += (size_t)snprintf(known + k, sizeof known - k, "%s%s",
                                  i ? " " : "", ROLE_NAMES[i]);
        snprintf(err, n, "color.%s: unknown role '%s' (known: %s)",
                 role, role, known);
        return -1;
    }
    if (parse_spec(spec, &d, &has_attr) < 0) {
        snprintf(err, n, "color.%s: bad colour '%s' (expected \"#rrggbb "
                 "[on #rrggbb] [bold] [dim] [reverse]\" or \"default\")",
                 role, spec);
        return -1;
    }
    for (i = 0; i < g_nover; i++)
        if (g_over[i].role == r)
            break;
    if (i == g_nover)
        g_nover++;
    g_over[i].role = r;
    g_over[i].def = d;
    g_over[i].has_attr = has_attr;
    rebuild();
    return 0;
}

void theme_clear_overrides(void)
{
    g_nover = 0;
    rebuild();
}

int theme_overrides(void)
{
    return g_nover;
}

static int over_index(int role)
{
    int i;

    for (i = 0; i < g_nover; i++)
        if (g_over[i].role == role)
            return i;
    return -1;
}

static style_t def_style(const role_def_t *d)
{
    style_t st;

    st.fg = d->fg;
    st.bg = d->bg;
    st.attr = d->attr;
    return st;
}

style_t theme_role_get(int role)
{
    if (role < 0 || role >= ROLE_COUNT)
        role = ROLE_DEFAULT;
    if (!g_built)
        rebuild();
    return def_style(&g_cur[role]);
}

style_t theme_role_base(int role)
{
    if (role < 0 || role >= ROLE_COUNT)
        role = ROLE_DEFAULT;
    return def_style(&THEMES[g_theme].roles[role]);
}

int theme_role_custom(int role)
{
    return over_index(role) >= 0;
}

void theme_role_reset(int role)
{
    int i = over_index(role);

    if (i < 0)
        return;
    /* keep the others in file order */
    memmove(&g_over[i], &g_over[i + 1], (size_t)(g_nover - i - 1) * sizeof g_over[0]);
    g_nover--;
    rebuild();
}

int theme_role_set(int role, style_t st)
{
    style_t base;
    int i;

    if (role < 0 || role >= ROLE_COUNT)
        return -1;
    st.attr &= ATTR_BOLD | ATTR_DIM | ATTR_REVERSE;
    if (st.fg != COLOR_DEFAULT)
        st.fg = 0x01000000u | (st.fg & 0xffffffu);
    if (st.bg != COLOR_DEFAULT)
        st.bg = 0x01000000u | (st.bg & 0xffffffu);
    base = theme_role_base(role);
    if (st.fg == base.fg && st.bg == base.bg && st.attr == base.attr) {
        theme_role_reset(role);
        return 0;
    }
    i = over_index(role);
    if (i < 0)
        i = g_nover++;
    g_over[i].role = role;
    g_over[i].def.fg = st.fg;
    g_over[i].def.bg = st.bg;
    g_over[i].def.attr = st.attr;
    g_over[i].def.mono = 0;
    g_over[i].has_attr = st.attr != 0;
    rebuild();
    return 0;
}

static size_t put_spec_color(char *buf, size_t n, size_t k, uint32_t c)
{
    if (k >= n)
        return k;
    if (c == COLOR_DEFAULT)
        return k + (size_t)snprintf(buf + k, n - k, "default");
    return k + (size_t)snprintf(buf + k, n - k, "#%06x", (unsigned)(c & 0xffffffu));
}

char *theme_spec_format(style_t st, char *buf, size_t n)
{
    size_t k = 0;

    if (!n)
        return buf;
    buf[0] = '\0';
    k = put_spec_color(buf, n, k, st.fg);
    if (st.bg != COLOR_DEFAULT && k < n) {
        k += (size_t)snprintf(buf + k, n - k, " on ");
        k = put_spec_color(buf, n, k, st.bg);
    }
    if ((st.attr & ATTR_BOLD) && k < n)
        k += (size_t)snprintf(buf + k, n - k, " bold");
    if ((st.attr & ATTR_DIM) && k < n)
        k += (size_t)snprintf(buf + k, n - k, " dim");
    if ((st.attr & ATTR_REVERSE) && k < n)
        k += (size_t)snprintf(buf + k, n - k, " reverse");
    return buf;
}

int theme_role_spec(int role, char *buf, size_t n)
{
    theme_spec_format(theme_role_get(role), buf, n);
    return theme_role_custom(role);
}

/* ------------------------------------------------------------------ */
/* detection                                                           */
/* ------------------------------------------------------------------ */

static int starts_with(const char *s, const char *p)
{
    return strncmp(s, p, strlen(p)) == 0;
}

static int ends_with(const char *s, const char *suf)
{
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && strcmp(s + a - b, suf) == 0;
}

int theme_detect(int cfg_colors)
{
    const char *nc = getenv("NO_COLOR");
    const char *term = getenv("TERM");
    const char *ct = getenv("COLORTERM");
    static const char *sixteen[] = {
        "xterm", "linux", "screen", "tmux", "rxvt", "konsole", "gnome",
        "alacritty", "kitty", "foot", "st", "putty", "cygwin", "ansi",
        "vte", "wezterm", "eterm", "iterm",
    };
    size_t i;

    if (cfg_colors != CONFIG_COLOR_AUTO)
        return cfg_colors;
    if (nc && *nc)
        return LEVEL_NONE;
    if (!term || !*term || strcmp(term, "dumb") == 0)
        return LEVEL_NONE;
    /* the Linux console has 16 colours whatever COLORTERM says (tmux
     * exports it to everything it runs), and GNU screen 4 drops 24-bit
     * colours: there it only lowers the level */
    if (starts_with(term, "linux"))
        return LEVEL_16;
    if (ct && (strcmp(ct, "truecolor") == 0 || strcmp(ct, "24bit") == 0) &&
        !starts_with(term, "screen"))
        return LEVEL_TRUE;
    if (ends_with(term, "-256color") || ends_with(term, "-direct"))
        return LEVEL_256;
    if (strstr(term, "color"))
        return LEVEL_16;
    for (i = 0; i < sizeof sixteen / sizeof sixteen[0]; i++)
        if (starts_with(term, sixteen[i]))
            return LEVEL_16;
    return LEVEL_8;
}

void theme_init(int level)
{
    switch (level) {
    case LEVEL_8: case LEVEL_16: case LEVEL_256: case LEVEL_TRUE:
        g_level = level;
        break;
    default:
        g_level = LEVEL_NONE;
        break;
    }
}

int theme_level(void)
{
    return g_level;
}

style_t theme_style(int role)
{
    style_t st;
    const role_def_t *d;

    if (role < 0 || role >= ROLE_COUNT)
        role = ROLE_DEFAULT;
    if (!g_built)
        rebuild();              /* theme_set() not called yet */
    d = &g_cur[role];
    if (g_level == LEVEL_NONE) {
        st.fg = st.bg = COLOR_DEFAULT;
        st.attr = d->mono;
    } else {
        st.fg = d->fg;
        st.bg = d->bg;
        st.attr = d->attr;
    }
    return st;
}

style_t theme_with_fg(style_t st, uint32_t fg)
{
    if (g_level != LEVEL_NONE)
        st.fg = fg;
    return st;
}

int theme_gradients(void)
{
    return g_level == LEVEL_TRUE || g_level == LEVEL_256;
}

uint32_t theme_gradient(double t)
{
    uint32_t a, b;
    double f;
    int r, g, bl;

    if (t < 0.0) t = 0.0;
    if (t > 1.0) t = 1.0;
    if (t < 0.5) { a = GRAD[0]; b = GRAD[1]; f = t * 2.0; }
    else         { a = GRAD[1]; b = GRAD[2]; f = (t - 0.5) * 2.0; }
    r  = (int)((double)((a >> 16) & 255) + f * ((double)((b >> 16) & 255) - (double)((a >> 16) & 255)) + 0.5);
    g  = (int)((double)((a >> 8) & 255) + f * ((double)((b >> 8) & 255) - (double)((a >> 8) & 255)) + 0.5);
    bl = (int)((double)(a & 255) + f * ((double)(b & 255) - (double)(a & 255)) + 0.5);
    return COLOR_RGB(r, g, bl);
}

int theme_level_role(double pct)
{
    if (pct >= 75.0)
        return ROLE_CPU_HIGH;
    if (pct >= 40.0)
        return ROLE_CPU_MID;
    return ROLE_CPU_LOW;
}

/* ------------------------------------------------------------------ */
/* quantization                                                        */
/* ------------------------------------------------------------------ */

static int sq(int v) { return v * v; }

/* Nearest xterm-256 index: the 6x6x6 cube or the 24-step grey ramp. */
static int to_256(int r, int g, int b)
{
    static const int lv[6] = { 0, 95, 135, 175, 215, 255 };
    int ci[3], c[3] = { r, g, b }, i, k, grey, gi, gv, dc, dg;

    for (k = 0; k < 3; k++) {
        int best = 0;
        for (i = 1; i < 6; i++)
            if (abs(lv[i] - c[k]) < abs(lv[best] - c[k]))
                best = i;
        ci[k] = best;
    }
    dc = sq(lv[ci[0]] - r) + sq(lv[ci[1]] - g) + sq(lv[ci[2]] - b);

    grey = (r + g + b) / 3;
    gi = grey < 8 ? 0 : (grey - 8) / 10;
    if (gi > 23)
        gi = 23;
    if (gi < 23 && abs(8 + 10 * (gi + 1) - grey) < abs(8 + 10 * gi - grey))
        gi++;
    gv = 8 + 10 * gi;
    dg = sq(gv - r) + sq(gv - g) + sq(gv - b);

    if (dg < dc)
        return 232 + gi;
    return 16 + 36 * ci[0] + 6 * ci[1] + ci[2];
}

/*
 * Nearest of the 8 or 16 ANSI colours. Plain RGB distance sends soft theme
 * colours to white or grey, so this goes by hue: unsaturated colours pick
 * black/grey/white by brightness, the rest pick the closest of the six
 * hues (red, yellow, green, cyan, blue, magenta), bright if light enough.
 * is_fg avoids black for text on the default background (on a coloured
 * background, dark text stays black).
 */
static int to_ansi(int r, int g, int b, int sixteen, int is_fg)
{
    int mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
    int mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
    int chroma = mx - mn, hue, idx;
    static const int hue_to_ansi[6] = { 1, 3, 2, 6, 4, 5 };

    if (chroma < 40 || (mx > 0 && chroma * 100 / mx < 25)) {
        if (THEMES[g_theme].light && is_fg) {
            /* dark text on a light background: black and grey stay */
            if (mx < 60)
                idx = 0;
            else if (mx < 200)
                idx = sixteen ? 8 : 0;
            else
                idx = 7;
            return idx;
        }
        if (mx < 60)
            idx = is_fg ? (sixteen ? 8 : 7) : 0;
        else if (mx < 150)
            idx = sixteen ? 8 : (is_fg ? 7 : 0);
        else if (mx < 215)
            idx = 7;
        else
            idx = sixteen ? 15 : 7;
        return idx;
    }

    /* hue in degrees */
    if (mx == r)
        hue = 60 * (g - b) / chroma;
    else if (mx == g)
        hue = 120 + 60 * (b - r) / chroma;
    else
        hue = 240 + 60 * (r - g) / chroma;
    if (hue < 0)
        hue += 360;
    idx = hue_to_ansi[((hue + 30) / 60) % 6];
    if (sixteen && mx >= 200)
        idx += 8;
    return idx;
}

/* xterm's values for the 16 ANSI colours, and their names */
static const uint32_t ANSI_RGB[16] = {
    0x000000, 0xcd0000, 0x00cd00, 0xcdcd00, 0x0000ee, 0xcd00cd, 0x00cdcd,
    0xe5e5e5, 0x7f7f7f, 0xff0000, 0x00ff00, 0xffff00, 0x5c5cff, 0xff00ff,
    0x00ffff, 0xffffff,
};
static const char *const ANSI_NAMES[8] = {
    "black", "red", "green", "yellow", "blue", "magenta", "cyan", "white",
};

static uint32_t rgb_256(int i)
{
    static const int lv[6] = { 0, 95, 135, 175, 215, 255 };

    if (i < 16)
        return ANSI_RGB[i];
    if (i >= 232) {
        int v = 8 + 10 * (i - 232);

        return (uint32_t)(v << 16 | v << 8 | v);
    }
    i -= 16;
    return (uint32_t)(lv[i / 36] << 16 | lv[i / 6 % 6] << 8 | lv[i % 6]);
}

uint32_t theme_quantize(uint32_t c, int is_fg, int on_default,
                        char *name, size_t n)
{
    int r = (int)((c >> 16) & 255), g = (int)((c >> 8) & 255),
        bl = (int)(c & 255), i;
    uint32_t out;

    if (c == COLOR_DEFAULT || g_level == LEVEL_NONE) {
        if (name && n)
            snprintf(name, n, "default");
        return COLOR_DEFAULT;
    }
    switch (g_level) {
    case LEVEL_TRUE:
        out = c & 0xffffffu;
        if (name && n)
            snprintf(name, n, "#%06x", (unsigned)out);
        break;
    case LEVEL_256:
        i = to_256(r, g, bl);
        out = rgb_256(i);
        if (name && n)
            snprintf(name, n, "#%06x (%d)", (unsigned)out, i);
        break;
    default:
        i = to_ansi(r, g, bl, g_level == LEVEL_16, is_fg && on_default);
        out = ANSI_RGB[i];
        if (name && n)
            snprintf(name, n, "%s%s", i >= 8 ? "bright " : "",
                     ANSI_NAMES[i & 7]);
        break;
    }
    return 0x01000000u | out;
}

static void put_color(term_buf_t *b, uint32_t c, int is_fg, int on_default)
{
    int r = (int)((c >> 16) & 255), g = (int)((c >> 8) & 255),
        bl = (int)(c & 255);

    switch (g_level) {
    case LEVEL_TRUE:
        term_buf_printf(b, ";%d;2;%d;%d;%d", is_fg ? 38 : 48, r, g, bl);
        break;
    case LEVEL_256:
        term_buf_printf(b, ";%d;5;%d", is_fg ? 38 : 48, to_256(r, g, bl));
        break;
    case LEVEL_16:
    case LEVEL_8:
        {
            int i = to_ansi(r, g, bl, g_level == LEVEL_16, is_fg && on_default);
            int base = is_fg ? (i < 8 ? 30 : 90) : (i < 8 ? 40 : 100);
            term_buf_printf(b, ";%d", base + (i & 7));
        }
        break;
    default:
        break;
    }
}

void theme_sgr(term_buf_t *b, style_t st)
{
    term_buf_append(b, "\x1b[0", 3);
    if (st.attr & ATTR_BOLD)
        term_buf_append(b, ";1", 2);
    if (st.attr & ATTR_DIM)
        term_buf_append(b, ";2", 2);
    if (st.attr & ATTR_REVERSE)
        term_buf_append(b, ";7", 2);
    if (g_level != LEVEL_NONE) {
        if (st.fg != COLOR_DEFAULT)
            put_color(b, st.fg, 1, st.bg == COLOR_DEFAULT);
        if (st.bg != COLOR_DEFAULT)
            put_color(b, st.bg, 0, 0);
    }
    term_buf_append(b, "m", 1);
}

/*
 * Only what differs from the terminal's current style: a new colour is
 * just its own parameter, and back to the default colour is 39 / 49.
 * Taking an attribute away needs a reset, so that case (and anything the
 * 8/16-colour mapping ties together) falls back to theme_sgr().
 */
void theme_sgr_from(term_buf_t *b, style_t from, style_t to)
{
    size_t start;

    if (from.attr & ~to.attr) {
        theme_sgr(b, to);
        return;
    }
    if (from.fg == to.fg && from.bg == to.bg && from.attr == to.attr)
        return;
    /* the 8/16 fg mapping depends on the background being the default */
    if ((g_level == LEVEL_8 || g_level == LEVEL_16) &&
        (from.bg == COLOR_DEFAULT) != (to.bg == COLOR_DEFAULT) &&
        to.fg != COLOR_DEFAULT && from.fg == to.fg) {
        theme_sgr(b, to);
        return;
    }
    term_buf_append(b, "\x1b[", 2);
    start = b->len;
    if ((to.attr & ~from.attr) & ATTR_BOLD)
        term_buf_append(b, ";1", 2);
    if ((to.attr & ~from.attr) & ATTR_DIM)
        term_buf_append(b, ";2", 2);
    if ((to.attr & ~from.attr) & ATTR_REVERSE)
        term_buf_append(b, ";7", 2);
    if (g_level != LEVEL_NONE) {
        if (from.fg != to.fg) {
            if (to.fg == COLOR_DEFAULT)
                term_buf_append(b, ";39", 3);
            else
                put_color(b, to.fg, 1, to.bg == COLOR_DEFAULT);
        }
        if (from.bg != to.bg) {
            if (to.bg == COLOR_DEFAULT)
                term_buf_append(b, ";49", 3);
            else
                put_color(b, to.bg, 0, 0);
        }
    }
    if (b->len == start) {          /* only colours changed, and no colour */
        b->len -= 2;
        return;
    }
    /* drop the first ';': an empty first parameter would mean reset */
    memmove(b->data + start, b->data + start + 1, b->len - start - 1);
    b->len--;
    term_buf_append(b, "m", 1);
}
