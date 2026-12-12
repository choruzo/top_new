/*
 * theme.h - colours by semantic role. Panels ask for a role ("cpu_high",
 * "selection"...) and the theme answers with a style for the colour depth
 * the terminal has. The built-in dark theme is defined in 24-bit RGB and
 * quantized on output to 256, 16 or 8 colours, or reduced to bold/reverse.
 */
#ifndef MTOP_THEME_H
#define MTOP_THEME_H

#include <stddef.h>
#include <stdint.h>

#include "term.h"

/* A colour is 0 (terminal default) or COLOR_RGB(r, g, b). */
#define COLOR_DEFAULT 0u
#define COLOR_RGB(r, g, b) \
    (0x01000000u | ((uint32_t)(r) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(b))

#define ATTR_BOLD    1u
#define ATTR_REVERSE 2u
#define ATTR_DIM     4u

typedef struct {
    uint32_t fg, bg;
    uint8_t attr;
} style_t;

enum {
    ROLE_DEFAULT,
    ROLE_DIM,           /* secondary text                          */
    ROLE_LABEL,         /* "load", "up", core numbers              */
    ROLE_VALUE,         /* figures next to a label                 */
    ROLE_BORDER,
    ROLE_BORDER_FOCUS,
    ROLE_TITLE,
    ROLE_TITLE_FOCUS,
    ROLE_COL_HEADER,    /* process table header row                */
    ROLE_COL_SORTED,    /* the header cell of the sort column      */
    ROLE_SELECTION,     /* selected row, focused panel             */
    ROLE_SELECTION_DIM, /* selected row, panel without focus       */
    ROLE_STATUS,        /* bottom status line                      */
    ROLE_STATUS_KEY,    /* key names in the status line            */
    ROLE_ALERT,         /* confirmations and errors                */
    ROLE_CPU_LOW,
    ROLE_CPU_MID,
    ROLE_CPU_HIGH,
    ROLE_MEM_USED,
    ROLE_MEM_CACHE,
    ROLE_SWAP,
    ROLE_BAR_TRACK,     /* empty part of a bar (background)        */
    ROLE_STATE_RUN,
    ROLE_STATE_BAD,     /* D and Z                                 */
    ROLE_STATE_STOP,
    ROLE_MARK,          /* marked processes (Space)                */
    ROLE_WATCHED,       /* watched-process indicator               */
    ROLE_TREE,          /* tree lines in the command column        */
    ROLE_GUARD_ARMED,   /* guard rule watching, condition false    */
    ROLE_GUARD_PENDING, /* condition true, waiting for duration    */
    ROLE_GUARD_FIRED,   /* the rule acted                          */
    ROLE_RX,            /* received / read rates and their bars    */
    ROLE_TX,            /* sent / written rates and their bars     */
    ROLE_GRAPH,         /* graph panel area (non-% metrics)        */
    ROLE_LINK_UP,       /* net state badge "up"                    */
    ROLE_LINK_DOWN,     /* net state badge "down"                  */
    ROLE_COUNT
};

/* Colour depth levels, same values as CONFIG_COLOR_*. */
enum { LEVEL_NONE = 0, LEVEL_8 = 8, LEVEL_16 = 16, LEVEL_256 = 256,
       LEVEL_TRUE = 24 };

/*
 * Pick the level: cfg_colors (config_t.colors) wins unless it is
 * CONFIG_COLOR_AUTO; then NO_COLOR or TERM=dumb/unset -> none,
 * COLORTERM=truecolor|24bit -> 24-bit, TERM *-256color -> 256, known colour
 * terminals (xterm, linux, screen, tmux, rxvt, *-color...) -> 16, else 8.
 */
int theme_detect(int cfg_colors);
void theme_init(int level);
int theme_level(void);

style_t theme_style(int role);

/*
 * Built-in themes: "dark" (the default), "light" (for light terminal
 * backgrounds) and "high-contrast". theme_set() picks one by name (NULL or
 * "" = dark) and returns -1 for an unknown name; the overrides stay.
 */
int theme_set(const char *name);
const char *theme_name(void);
int theme_count(void);
const char *theme_name_at(int i);
const char *theme_names(void);          /* "dark light high-contrast" */

/* Stable lowercase role names ("cpu_high", "border_focus"...) for
 * color.<role> lines; theme_role_find() returns -1 for an unknown one. */
const char *theme_role_name(int role);
int theme_role_find(const char *name);

/*
 * color.<role> = <spec> on top of any theme. spec is
 * "FG [on BG] [bold] [dim] [reverse]", FG and BG being "#rrggbb" or
 * "default" (the terminal's colour); "default" alone is the terminal's
 * colours without attributes. Attributes given also replace what is used
 * without colours. Returns 0, or -1 with "color.<role>: ..." in err.
 */
int theme_override(const char *role, const char *spec, char *err, size_t n);
void theme_clear_overrides(void);
int theme_overrides(void);

/*
 * The colours of a role as the table has them, whatever the colour level:
 * theme_role_get() the effective ones (theme plus override),
 * theme_role_base() the theme's own. theme_role_custom() tells whether a
 * color.<role> override is in force.
 */
style_t theme_role_get(int role);
style_t theme_role_base(int role);
int theme_role_custom(int role);

/*
 * Override a role with st (fg, bg, attr), as a color.<role> line would.
 * A value equal to the theme's drops the override instead. Attributes
 * other than bold, dim and reverse are ignored. Returns 0, -1 for a bad
 * role.
 */
int theme_role_set(int role, style_t st);
/* Drop the override of a role: back to the theme's value. */
void theme_role_reset(int role);

/*
 * The spec text of st, as color.<role> takes it: "#rrggbb on #rrggbb
 * bold dim reverse", "default" for a terminal colour ("default on
 * #202020"), "default" alone for no colours and no attributes. Writes at
 * most n bytes (40 are always enough) and returns buf.
 */
char *theme_spec_format(style_t st, char *buf, size_t n);
/* The effective spec of a role into buf; returns theme_role_custom(). */
int theme_role_spec(int role, char *buf, size_t n);

/*
 * What colour c becomes at the current level: c itself in 24-bit, the
 * nearest xterm-256 colour, or one of the 8/16 ANSI colours (their usual
 * xterm values; the real ones depend on the terminal's palette).
 * COLOR_DEFAULT stays the default, and so does everything without colours.
 * is_fg / on_default as in the output (text on the terminal's background
 * maps differently). name (may be NULL) gets a short description:
 * "#d75f5f (167)", "bright red", "default".
 */
uint32_t theme_quantize(uint32_t c, int is_fg, int on_default,
                        char *name, size_t n);

/* Same style with another foreground (keeps bg and attributes). */
style_t theme_with_fg(style_t st, uint32_t fg);

/*
 * Colour of a bar cell at position t (0..1) along the bar: a green ->
 * yellow -> red gradient interpolated in RGB. Only meaningful when
 * theme_gradients() is true (24-bit and 256 colours).
 */
uint32_t theme_gradient(double t);
int theme_gradients(void);

/* Role for a percentage: low / mid / high thresholds of the cpu colours. */
int theme_level_role(double pct);

/* Append the SGR sequence that selects st ("\e[0;...m", reset included). */
void theme_sgr(term_buf_t *b, style_t st);

/* The shortest SGR that turns the terminal's style from into to (nothing
 * when they match); a full theme_sgr() when an attribute goes away. */
void theme_sgr_from(term_buf_t *b, style_t from, style_t to);

#endif /* MTOP_THEME_H */
