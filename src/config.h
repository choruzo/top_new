/*
 * config.h - user configuration: built-in defaults, ~/.config/mtop/mtoprc and
 * command-line overrides. Plain "key = value" lines, '#' comments. This module
 * only parses and validates; it does not know about drawing.
 *
 * Phase 1 contract: the UI reads config_t; the layout and columns strings are
 * interpreted by the UI (layout.c / columns.c), not here.
 */
#ifndef MTOP_CONFIG_H
#define MTOP_CONFIG_H

#include <stddef.h>

/* Colour depth. CONFIG_COLOR_AUTO means detect from TERM/COLORTERM/NO_COLOR. */
enum {
    CONFIG_COLOR_AUTO = -1,
    CONFIG_COLOR_NONE = 0,
    CONFIG_COLOR_8    = 8,
    CONFIG_COLOR_16   = 16,
    CONFIG_COLOR_256  = 256,
    CONFIG_COLOR_TRUE = 24       /* 24-bit "truecolor" */
};

/* Same limits as guard.h (GUARD_RULES_MAX, GUARD_TEXT_MAX). */
#define CONFIG_RULES_MAX 32
#define CONFIG_RULE_LEN  256
#define CONFIG_COLORS_MAX 48
#define CONFIG_ALERTS_MAX 16

/* Tri-state for options that default to auto-detection. */
enum { CONFIG_AUTO = -1, CONFIG_OFF = 0, CONFIG_ON = 1 };

typedef struct {
    char layout[512];   /* layout expression; "" = built-in default        */
    char columns[256];  /* space-separated column ids; "" = default        */
    char sort[32];      /* column id to sort by; "" = default              */
    int sort_desc;      /* CONFIG_AUTO = column's natural order            */
    double delay;       /* refresh interval in seconds, > 0                */
    int colors;         /* CONFIG_COLOR_*                                  */
    int ascii;          /* CONFIG_AUTO (from locale), OFF = UTF-8, ON      */
    int mouse;          /* CONFIG_AUTO / OFF / ON (used from phase 2)      */
    char theme[32];     /* theme name; "" = default                        */
    int cmdline;        /* OFF = show comm, ON = full command line (phase 2) */
    int hide_kthreads;  /* OFF = show kernel threads, ON = hide them        */
    char user[64];      /* only this user's processes; "" = everyone       */
    int tree;           /* OFF = flat list, ON = process tree (phase 3)    */
    int threads;        /* OFF = processes, ON = one row per thread (ph. 5) */
    char watch_pids[256]; /* PIDs to watch at startup, "1234,5678"        */
    char watch_name[64];  /* also watch processes whose name contains it  */
    /* phase 4: guard rules ("rule = ..." may repeat; see guard.h) */
    char rules[CONFIG_RULES_MAX][CONFIG_RULE_LEN];
    int nrules;
    int dry_run;          /* OFF / ON                                      */
    double guard_interval;/* seconds between guard samples (0.05 .. 60)    */
    double guard_ttl;     /* max life of a detached/headless guard, s      */
    /* phase 7: colour overrides, "color.<role> = <spec>" lines, kept as
     * text in file order; the theme (theme.c) interprets them. <role> is a
     * theme role name ("cpu_high", "border"...), <spec> is
     * "#rrggbb [on #rrggbb] [bold] [dim] [reverse]" or "default". */
    struct { char role[32]; char spec[64]; } colors_over[CONFIG_COLORS_MAX];
    int ncolors_over;
    /* 1.4: "alert.<name> = <value>" lines, interpreted by diagnosis.c */
    struct { char name[16]; char value[24]; } alerts[CONFIG_ALERTS_MAX];
    int nalerts;
    /* 1.1: "profile = NAME" in mtoprc (see profile.h); "" = none */
    char profile[33];
} config_t;

/* Fill c with the built-in defaults. */
void config_defaults(config_t *c);

/*
 * Load a config file on top of c. path NULL means the default location:
 * $XDG_CONFIG_HOME/mtop/mtoprc, else $HOME/.config/mtop/mtoprc.
 * A missing default file is not an error. Returns 0 on success, -1 on error
 * with a one-line message ("file:line: ...") in err.
 */
int config_load(config_t *c, const char *path, char *err, size_t errcap);

/*
 * Like config_load(), but allow_profile says whether a "profile = NAME" key
 * is accepted. profile_load() uses 0 for the profile file itself, because a
 * profile must not select another profile.
 */
int config_load_ex(config_t *c, const char *path, int allow_profile,
                   char *err, size_t errcap);

/*
 * Set one key from a string, as a config line or a command-line option would.
 * Returns 0, or -1 with a message in err for an unknown key or a bad value.
 */
int config_set(config_t *c, const char *key, const char *value,
               char *err, size_t errcap);

/*
 * Path of the config file: path if not NULL, else the default location
 * ($XDG_CONFIG_HOME/mtop/mtoprc, else $HOME/.config/mtop/mtoprc). Writes
 * into buf; returns buf, or NULL with a message if no location can be made.
 */
const char *config_path(const char *path, char *buf, size_t cap,
                        char *err, size_t errcap);

/*
 * Directory holding the configuration ($XDG_CONFIG_HOME/mtop, else
 * $HOME/.config/mtop). Writes into buf; returns buf, or NULL with a message
 * if no location can be made. The directory is not created.
 */
const char *config_dir(char *buf, size_t cap, char *err, size_t errcap);

/*
 * Save settings into the config file at path (NULL = default location; the
 * directory is created 0700 if missing). For each keys[i]: the first
 * "key = ..." line in the file is replaced by "key = values[i]" and later
 * duplicates are removed; a key not in the file is appended. values[i] NULL
 * removes the key. Every other line (comments, blank lines, other keys,
 * rules, color.* lines not named) is kept byte for byte. The write is
 * atomic (temp file in the same directory + fsync + rename) and keeps the
 * file mode. Values are written as given; a value with leading/trailing
 * spaces or a '#' is double-quoted. Returns 0, or -1 with a message.
 */
int config_write_keys(const char *path, const char *const keys[],
                      const char *const values[], int n,
                      char *err, size_t errcap);

#endif /* MTOP_CONFIG_H */
