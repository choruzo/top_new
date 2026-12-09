/*
 * config.c - user configuration: defaults, the mtoprc parser and validation.
 * Only parsing lives here; the UI decides what the strings mean.
 */
#define _GNU_SOURCE

#include "config.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Longest path we build for the default config file. */
#define CONFIG_PATH_MAX 4096

static void set_err(char *err, size_t errcap, const char *fmt, ...)
{
    va_list ap;

    if (!err || errcap == 0)
        return;
    va_start(ap, fmt);
    vsnprintf(err, errcap, fmt, ap);
    va_end(ap);
}

void config_defaults(config_t *c)
{
    memset(c, 0, sizeof *c);
    c->sort_desc = CONFIG_AUTO;
    c->delay = 2.0;
    c->colors = CONFIG_COLOR_AUTO;
    c->ascii = CONFIG_AUTO;
    c->mouse = CONFIG_AUTO;
    c->cmdline = CONFIG_OFF;
    c->hide_kthreads = CONFIG_OFF;
    c->tree = CONFIG_OFF;
    c->ncolors_over = 0;
    c->threads = CONFIG_OFF;
    c->nrules = 0;
    c->dry_run = CONFIG_OFF;
    c->guard_interval = 0.25;
    c->guard_ttl = 3600.0;
}

/* Trim leading and trailing ASCII whitespace in place; returns the start. */
static char *trim(char *s)
{
    char *end;

    while (*s && isspace((unsigned char)*s))
        s++;
    end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1]))
        end--;
    *end = '\0';
    return s;
}

static int copy_string(char *dst, size_t cap, const char *src,
                       const char *key, char *err, size_t errcap)
{
    size_t n = strlen(src);

    if (n >= cap) {
        set_err(err, errcap, "%s value too long (max %zu characters)",
                key, cap - 1);
        return -1;
    }
    memcpy(dst, src, n + 1);
    return 0;
}

static int parse_tristate(const char *v, int *out)
{
    if (strcmp(v, "auto") == 0)
        *out = CONFIG_AUTO;
    else if (strcmp(v, "on") == 0 || strcmp(v, "yes") == 0 ||
             strcmp(v, "true") == 0)
        *out = CONFIG_ON;
    else if (strcmp(v, "off") == 0 || strcmp(v, "no") == 0 ||
             strcmp(v, "false") == 0)
        *out = CONFIG_OFF;
    else
        return -1;
    return 0;
}

static int parse_colors(const char *v, int *out)
{
    if (strcmp(v, "auto") == 0)
        *out = CONFIG_COLOR_AUTO;
    else if (strcmp(v, "none") == 0)
        *out = CONFIG_COLOR_NONE;
    else if (strcmp(v, "8") == 0)
        *out = CONFIG_COLOR_8;
    else if (strcmp(v, "16") == 0)
        *out = CONFIG_COLOR_16;
    else if (strcmp(v, "256") == 0)
        *out = CONFIG_COLOR_256;
    else if (strcmp(v, "true") == 0)
        *out = CONFIG_COLOR_TRUE;
    else
        return -1;
    return 0;
}

/*
 * strtod() with a full-string check. The range check also rejects NaN and
 * infinities (both comparisons are false for NaN), so no <math.h> is needed.
 */
static int parse_delay(const char *v, double *out)
{
    char *end;
    double d;

    errno = 0;
    d = strtod(v, &end);
    if (end == v || *end != '\0' || errno == ERANGE)
        return -1;
    if (!(d >= 0.1 && d <= 3600.0))
        return -1;
    *out = d;
    return 0;
}

/* Case for the "unknown key" hint. */
static const char *const known_keys[] = {
    "layout", "columns", "sort", "delay", "colors", "ascii", "mouse", "theme",
    "cmdline", "hide_kthreads", "user", "tree", "watch_pids", "watch_name", "rule", "dry_run", "threads", "guard_interval",
    "guard_ttl"
};

static int edit_distance(const char *a, const char *b)
{
    int prev[64], cur[64];
    size_t i, j, la = strlen(a), lb = strlen(b);

    if (la >= sizeof prev / sizeof prev[0] ||
        lb >= sizeof cur / sizeof cur[0])
        return 1000;
    for (j = 0; j <= lb; j++)
        prev[j] = (int)j;
    for (i = 1; i <= la; i++) {
        cur[0] = (int)i;
        for (j = 1; j <= lb; j++) {
            int sub = prev[j - 1] + (a[i - 1] != b[j - 1]);
            int del = prev[j] + 1;
            int ins = cur[j - 1] + 1;
            int best = sub < del ? sub : del;

            cur[j] = best < ins ? best : ins;
        }
        memcpy(prev, cur, (lb + 1) * sizeof prev[0]);
    }
    return prev[lb];
}

static const char *suggest_key(const char *key)
{
    const char *best = NULL;
    int bestd = 3;
    size_t i;

    for (i = 0; i < sizeof known_keys / sizeof known_keys[0]; i++) {
        int d = edit_distance(key, known_keys[i]);

        if (d < bestd) {
            bestd = d;
            best = known_keys[i];
        }
    }
    return best;
}

int config_set(config_t *c, const char *key, const char *value,
               char *err, size_t errcap)
{
    if (err && errcap)
        err[0] = '\0';
    if (!c || !key || !value) {
        set_err(err, errcap, "invalid argument");
        return -1;
    }

    if (strcmp(key, "layout") == 0)
        return copy_string(c->layout, sizeof c->layout, value, key, err, errcap);
    if (strcmp(key, "columns") == 0)
        return copy_string(c->columns, sizeof c->columns, value, key, err, errcap);
    /* color.<role> = <spec>: stored as text, validated by the theme */
    if (strncmp(key, "color.", 6) == 0) {
        const char *role = key + 6;
        int i;

        if (!*role || strlen(role) >= sizeof c->colors_over[0].role) {
            set_err(err, errcap, "bad colour key '%s'", key);
            return -1;
        }
        if (strlen(value) >= sizeof c->colors_over[0].spec) {
            set_err(err, errcap, "colour value too long for %s", key);
            return -1;
        }
        for (i = 0; i < c->ncolors_over; i++)
            if (strcmp(c->colors_over[i].role, role) == 0)
                break;
        if (i == c->ncolors_over) {
            if (c->ncolors_over >= CONFIG_COLORS_MAX) {
                set_err(err, errcap, "too many colour overrides (at most %d)",
                        CONFIG_COLORS_MAX);
                return -1;
            }
            c->ncolors_over++;
            snprintf(c->colors_over[i].role, sizeof c->colors_over[i].role,
                     "%s", role);
        }
        snprintf(c->colors_over[i].spec, sizeof c->colors_over[i].spec,
                 "%s", value);
        return 0;
    }
    if (strcmp(key, "theme") == 0)
        return copy_string(c->theme, sizeof c->theme, value, key, err, errcap);

    if (strcmp(key, "sort") == 0) {
        const char *v = value;
        int desc = CONFIG_AUTO;

        if (*v == '-') {
            desc = 1;
            v++;
        } else if (*v == '+') {
            desc = 0;
            v++;
        }
        if (*v == '\0') {
            set_err(err, errcap, "bad value for sort: '%s'", value);
            return -1;
        }
        if (copy_string(c->sort, sizeof c->sort, v, key, err, errcap) != 0)
            return -1;
        c->sort_desc = desc;
        return 0;
    }

    if (strcmp(key, "delay") == 0) {
        if (parse_delay(value, &c->delay) != 0) {
            set_err(err, errcap,
                    "bad value for delay: '%s' (expected 0.1 to 3600 seconds)",
                    value);
            return -1;
        }
        return 0;
    }

    if (strcmp(key, "colors") == 0) {
        if (parse_colors(value, &c->colors) != 0) {
            set_err(err, errcap,
                    "bad value for colors: '%s' "
                    "(expected auto, none, 8, 16, 256 or true)", value);
            return -1;
        }
        return 0;
    }

    if (strcmp(key, "ascii") == 0 || strcmp(key, "mouse") == 0) {
        int *slot = (key[0] == 'a') ? &c->ascii : &c->mouse;

        if (parse_tristate(value, slot) != 0) {
            set_err(err, errcap,
                    "bad value for %s: '%s' "
                    "(expected auto, on, off, yes, no, true or false)",
                    key, value);
            return -1;
        }
        return 0;
    }

    /*
     * Plain switches: the same on/off words as ascii and mouse, but "auto"
     * has no meaning here and would leave -1 in a boolean slot.
     */
    if (strcmp(key, "cmdline") == 0 || strcmp(key, "hide_kthreads") == 0 ||
        strcmp(key, "tree") == 0 || strcmp(key, "dry_run") == 0 ||
        strcmp(key, "threads") == 0) {
        int *slot = (key[0] == 'c') ? &c->cmdline
                  : (strcmp(key, "threads") == 0) ? &c->threads
                  : (key[0] == 't') ? &c->tree
                  : (key[0] == 'd') ? &c->dry_run : &c->hide_kthreads;
        int v;

        if (parse_tristate(value, &v) != 0 || v == CONFIG_AUTO) {
            set_err(err, errcap,
                    "bad value for %s: '%s' "
                    "(expected on, off, yes, no, true or false)",
                    key, value);
            return -1;
        }
        *slot = v;
        return 0;
    }

    if (strcmp(key, "user") == 0)
        return copy_string(c->user, sizeof c->user, value, key, err, errcap);
    /* each "rule" line adds one rule; the guard validates the syntax */
    if (strcmp(key, "rule") == 0) {
        if (c->nrules >= CONFIG_RULES_MAX) {
            set_err(err, errcap, "too many rules (at most %d)",
                    CONFIG_RULES_MAX);
            return -1;
        }
        if (copy_string(c->rules[c->nrules], sizeof c->rules[0], value, key,
                        err, errcap) != 0)
            return -1;
        c->nrules++;
        return 0;
    }
    if (strcmp(key, "guard_interval") == 0 || strcmp(key, "guard_ttl") == 0) {
        char *end;
        double v = strtod(value, &end);
        int ttl = (key[6] == 't');

        while (*end == ' ' || *end == '\t')
            end++;
        if (*end == 's')
            end++;
        if (end == value || *end ||
            (ttl ? (v < 1.0 || v > 7 * 86400.0) : (v < 0.05 || v > 60.0))) {
            set_err(err, errcap, ttl
                    ? "bad value for guard_ttl: '%s' (1 to 604800 seconds)"
                    : "bad value for guard_interval: '%s' (0.05 to 60 seconds)",
                    value);
            return -1;
        }
        if (ttl)
            c->guard_ttl = v;
        else
            c->guard_interval = v;
        return 0;
    }
    if (strcmp(key, "watch_name") == 0)
        return copy_string(c->watch_name, sizeof c->watch_name, value, key,
                           err, errcap);
    if (strcmp(key, "watch_pids") == 0) {
        const char *q;

        for (q = value; *q; q++)
            if (!((*q >= '0' && *q <= '9') || *q == ',' || *q == ' ')) {
                set_err(err, errcap,
                        "bad value for watch_pids: '%s' "
                        "(expected PIDs separated by commas)", value);
                return -1;
            }
        return copy_string(c->watch_pids, sizeof c->watch_pids, value, key,
                           err, errcap);
    }

    {
        const char *hint = suggest_key(key);

        if (hint)
            set_err(err, errcap, "unknown key '%s' (did you mean '%s'?)",
                    key, hint);
        else
            set_err(err, errcap, "unknown key '%s'", key);
    }
    return -1;
}

int config_load(config_t *c, const char *path, char *err, size_t errcap)
{
    char defpath[CONFIG_PATH_MAX];
    const char *open_path = path;
    int is_default = 0;
    FILE *f;
    char *line = NULL;
    size_t linecap = 0;
    ssize_t len;
    int lineno = 0, rc = 0;

    if (err && errcap)
        err[0] = '\0';
    if (!c) {
        set_err(err, errcap, "invalid argument");
        return -1;
    }

    if (!path) {
        const char *xdg = getenv("XDG_CONFIG_HOME");
        const char *home = getenv("HOME");
        int n;

        if (xdg && *xdg)
            n = snprintf(defpath, sizeof defpath, "%s/mtop/mtoprc", xdg);
        else if (home && *home)
            n = snprintf(defpath, sizeof defpath,
                         "%s/.config/mtop/mtoprc", home);
        else
            return 0;           /* no place to look: nothing to load */
        if (n < 0 || (size_t)n >= sizeof defpath) {
            set_err(err, errcap, "config path is too long");
            return -1;
        }
        open_path = defpath;
        is_default = 1;
    }

    f = fopen(open_path, "r");
    if (!f) {
        /* A missing default file is normal; a missing explicit one is not. */
        if (is_default && errno == ENOENT)
            return 0;
        set_err(err, errcap, "%s: %s", open_path, strerror(errno));
        return -1;
    }

    while ((len = getline(&line, &linecap, f)) != -1) {
        char *s, *eq, *key, *value;
        char msg[256];

        lineno++;
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
            line[--len] = '\0';

        s = trim(line);
        if (*s == '\0' || *s == '#')
            continue;

        eq = strchr(s, '=');
        if (!eq) {
            set_err(err, errcap, "%s:%d: expected key = value",
                    open_path, lineno);
            rc = -1;
            break;
        }
        *eq = '\0';
        key = trim(s);
        value = trim(eq + 1);
        if (*key == '\0') {
            set_err(err, errcap, "%s:%d: empty key", open_path, lineno);
            rc = -1;
            break;
        }

        /* Quotes are optional and must wrap the whole value. */
        if (*value == '"' || *value == '\'') {
            size_t vlen = strlen(value);

            if (vlen < 2 || value[vlen - 1] != *value) {
                set_err(err, errcap, "%s:%d: unterminated quoted value",
                        open_path, lineno);
                rc = -1;
                break;
            }
            value[vlen - 1] = '\0';
            value++;
        }

        if (config_set(c, key, value, msg, sizeof msg) != 0) {
            set_err(err, errcap, "%s:%d: %s", open_path, lineno, msg);
            rc = -1;
            break;
        }
    }

    if (rc == 0 && ferror(f)) {
        set_err(err, errcap, "%s: read error", open_path);
        rc = -1;
    }
    free(line);
    fclose(f);
    return rc;
}

/* ---- phase 7 contract stubs (the data side implements them) ---------- */

const char *config_path(const char *path, char *buf, size_t cap,
                        char *err, size_t errcap)
{
    (void)path; (void)buf; (void)cap;
    set_err(err, errcap, "not implemented yet");
    return NULL;
}

int config_write_keys(const char *path, const char *const keys[],
                      const char *const values[], int n,
                      char *err, size_t errcap)
{
    (void)path; (void)keys; (void)values; (void)n;
    set_err(err, errcap, "saving the configuration is not implemented yet");
    return -1;
}
