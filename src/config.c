/*
 * config.c - user configuration: defaults, the mtoprc parser and validation.
 * Only parsing lives here; the UI decides what the strings mean.
 */
#define _GNU_SOURCE

#include "config.h"
#include "profile.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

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
    "guard_ttl", "profile"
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
    /* alert.<name> = <value>: stored as text, validated by the diagnosis */
    if (strncmp(key, "alert.", 6) == 0) {
        const char *name = key + 6;
        int i;

        if (!*name || strlen(name) >= sizeof c->alerts[0].name) {
            set_err(err, errcap, "bad alert key '%s'", key);
            return -1;
        }
        if (strlen(value) >= sizeof c->alerts[0].value) {
            set_err(err, errcap, "value too long for %s", key);
            return -1;
        }
        for (i = 0; i < c->nalerts; i++)
            if (strcmp(c->alerts[i].name, name) == 0)
                break;
        if (i == CONFIG_ALERTS_MAX) {
            set_err(err, errcap, "too many alert settings (at most %d)",
                    CONFIG_ALERTS_MAX);
            return -1;
        }
        if (i == c->nalerts)
            c->nalerts++;
        strcpy(c->alerts[i].name, name);
        strcpy(c->alerts[i].value, value);
        return 0;
    }
    if (strcmp(key, "theme") == 0)
        return copy_string(c->theme, sizeof c->theme, value, key, err, errcap);

    if (strcmp(key, "profile") == 0) {
        if (*value && !profile_name_ok(value)) {
            set_err(err, errcap,
                    "bad profile name '%s' (1-%d characters, "
                    "[A-Za-z0-9._-], not starting with '.')",
                    value, PROFILE_NAME_MAX - 1);
            return -1;
        }
        return copy_string(c->profile, sizeof c->profile, value, key, err,
                           errcap);
    }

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

/*
 * Inside double quotes only "\\" and \" are escapes (config_write_keys()
 * emits those). Everything else keeps its backslash, so a value such as
 * "C:\temp" written by hand still means what it looks like.
 */
static void unescape_double(char *s)
{
    char *r = s, *w = s;

    while (*r) {
        if (*r == '\\' && (r[1] == '\\' || r[1] == '"')) {
            *w++ = r[1];
            r += 2;
        } else {
            *w++ = *r++;
        }
    }
    *w = '\0';
}

int config_load(config_t *c, const char *path, char *err, size_t errcap)
{
    return config_load_ex(c, path, 1, err, errcap);
}

int config_load_ex(config_t *c, const char *path, int allow_profile,
                   char *err, size_t errcap)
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
            char quote = *value;
            size_t vlen = strlen(value);

            if (vlen < 2 || value[vlen - 1] != quote) {
                set_err(err, errcap, "%s:%d: unterminated quoted value",
                        open_path, lineno);
                rc = -1;
                break;
            }
            value[vlen - 1] = '\0';
            value++;
            if (quote == '"')
                unescape_double(value);
        }

        if (strcmp(key, "profile") == 0 && !allow_profile) {
            set_err(err, errcap,
                    "%s:%d: 'profile' is not allowed inside a profile",
                    open_path, lineno);
            rc = -1;
            break;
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

/* ---- phase 7: config_path and atomic config_write_keys -------------- */

const char *config_dir(char *buf, size_t cap, char *err, size_t errcap)
{
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    int n;

    if (!buf || cap == 0) {
        set_err(err, errcap, "invalid buffer for the config directory");
        return NULL;
    }
    if (xdg && *xdg)
        n = snprintf(buf, cap, "%s/mtop", xdg);
    else if (home && *home)
        n = snprintf(buf, cap, "%s/.config/mtop", home);
    else {
        set_err(err, errcap,
                "no config location: set XDG_CONFIG_HOME or HOME");
        return NULL;
    }
    if (n < 0 || (size_t)n >= cap) {
        set_err(err, errcap, "config path is too long");
        return NULL;
    }
    return buf;
}

const char *config_path(const char *path, char *buf, size_t cap,
                        char *err, size_t errcap)
{
    int n;

    if (!buf || cap == 0) {
        set_err(err, errcap, "invalid buffer for the config path");
        return NULL;
    }
    if (path) {
        if (strlen(path) >= cap) {
            set_err(err, errcap, "config path is too long");
            return NULL;
        }
        memcpy(buf, path, strlen(path) + 1);
        return buf;
    }
    {
        char dir[CONFIG_PATH_MAX];

        if (!config_dir(dir, sizeof dir, err, errcap))
            return NULL;
        n = snprintf(buf, cap, "%s/mtoprc", dir);
    }
    if (n < 0 || (size_t)n >= cap) {
        set_err(err, errcap, "config path is too long");
        return NULL;
    }
    return buf;
}

/* Growable byte buffer used to build the new file in memory. */
typedef struct {
    char *data;
    size_t len, cap;
} strbuf_t;

static int sb_add(strbuf_t *b, const char *s, size_t n)
{
    if (b->len + n > b->cap) {
        size_t cap = b->cap ? b->cap : 512;
        char *p;

        while (cap < b->len + n)
            cap *= 2;
        p = realloc(b->data, cap);
        if (!p)
            return -1;
        b->data = p;
        b->cap = cap;
    }
    memcpy(b->data + b->len, s, n);
    b->len += n;
    return 0;
}

static int sb_puts(strbuf_t *b, const char *s)
{
    return sb_add(b, s, strlen(s));
}

/* Create every missing component of dir with mode 0700. */
static int mkdir_p(const char *dir, char *err, size_t errcap)
{
    char path[CONFIG_PATH_MAX];
    size_t i, n;

    n = strlen(dir);
    if (n >= sizeof path) {
        set_err(err, errcap, "%s: path is too long", dir);
        return -1;
    }
    memcpy(path, dir, n + 1);
    for (i = 1; i < n; i++) {
        if (path[i] != '/')
            continue;
        path[i] = '\0';
        if (mkdir(path, 0700) != 0 && errno != EEXIST) {
            set_err(err, errcap, "cannot create %s: %s", path,
                    strerror(errno));
            return -1;
        }
        path[i] = '/';
    }
    if (mkdir(path, 0700) != 0 && errno != EEXIST) {
        set_err(err, errcap, "cannot create %s: %s", path, strerror(errno));
        return -1;
    }
    return 0;
}

/* Split path into its directory (without trailing slash) in out. */
static int path_dir(const char *path, char *out, size_t cap,
                    char *err, size_t errcap)
{
    const char *slash = strrchr(path, '/');
    size_t n;

    if (!slash) {
        if (cap < 2) {
            set_err(err, errcap, "path is too long");
            return -1;
        }
        memcpy(out, ".", 2);
        return 0;
    }
    n = (size_t)(slash - path);
    if (n == 0)
        n = 1;                  /* "/file" -> "/" */
    if (n >= cap) {
        set_err(err, errcap, "%s: path is too long", path);
        return -1;
    }
    memcpy(out, path, n);
    out[n] = '\0';
    return 0;
}

/*
 * Resolve the file we actually rewrite. A symlinked mtoprc keeps being a
 * symlink: the target is rewritten instead, which is what an editor or a
 * dotfile manager expects.
 */
static int resolve_target(const char *path, char *out, size_t cap,
                          char *err, size_t errcap)
{
    struct stat st;
    char resolved[CONFIG_PATH_MAX];

    if (lstat(path, &st) == 0 && S_ISLNK(st.st_mode)) {
        char target[CONFIG_PATH_MAX];
        ssize_t n = readlink(path, target, sizeof target - 1);

        if (n < 0) {
            set_err(err, errcap, "%s: %s", path, strerror(errno));
            return -1;
        }
        target[n] = '\0';
        if (realpath(path, resolved)) {
            if (strlen(resolved) >= cap) {
                set_err(err, errcap, "%s: path is too long", path);
                return -1;
            }
            memcpy(out, resolved, strlen(resolved) + 1);
            return 0;
        }
        /* Dangling symlink: resolve the target relative to the link. */
        if (target[0] == '/') {
            if (strlen(target) >= cap) {
                set_err(err, errcap, "%s: path is too long", path);
                return -1;
            }
            memcpy(out, target, strlen(target) + 1);
            return 0;
        }
        {
            char dir[CONFIG_PATH_MAX];
            int m;

            if (path_dir(path, dir, sizeof dir, err, errcap) != 0)
                return -1;
            m = snprintf(out, cap, "%s/%s", dir, target);
            if (m < 0 || (size_t)m >= cap) {
                set_err(err, errcap, "%s: path is too long", path);
                return -1;
            }
        }
        return 0;
    }
    if (strlen(path) >= cap) {
        set_err(err, errcap, "%s: path is too long", path);
        return -1;
    }
    memcpy(out, path, strlen(path) + 1);
    return 0;
}

/* Read the whole file. A missing file is an empty file. */
static int read_whole(const char *path, strbuf_t *out, char *err, size_t errcap)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    char buf[8192];

    if (fd < 0) {
        if (errno == ENOENT)
            return 0;
        set_err(err, errcap, "%s: %s", path, strerror(errno));
        return -1;
    }
    for (;;) {
        ssize_t n = read(fd, buf, sizeof buf);

        if (n < 0) {
            if (errno == EINTR)
                continue;
            set_err(err, errcap, "%s: %s", path, strerror(errno));
            close(fd);
            return -1;
        }
        if (n == 0)
            break;
        if (sb_add(out, buf, (size_t)n) != 0) {
            set_err(err, errcap, "out of memory");
            close(fd);
            return -1;
        }
    }
    if (close(fd) != 0) {
        set_err(err, errcap, "%s: %s", path, strerror(errno));
        return -1;
    }
    return 0;
}

/* Does the value need double quotes so config_load() reads it back? */
static int value_needs_quote(const char *v)
{
    size_t n = strlen(v);

    if (n && (isspace((unsigned char)v[0]) ||
              isspace((unsigned char)v[n - 1])))
        return 1;
    if (v[0] == '"' || v[0] == '\'' || v[0] == '#')
        return 1;
    for (; *v; v++)
        if (*v == '#' || *v == '"' || *v == '\\')
            return 1;
    return 0;
}

static int append_key_line(strbuf_t *b, const char *key, const char *value,
                           const char *eol)
{
    const char *p;

    if (sb_puts(b, key) != 0 || sb_puts(b, " = ") != 0)
        return -1;
    if (value_needs_quote(value)) {
        if (sb_add(b, "\"", 1) != 0)
            return -1;
        for (p = value; *p; p++) {
            if (*p == '"' || *p == '\\') {
                if (sb_add(b, "\\", 1) != 0)
                    return -1;
            }
            if (sb_add(b, p, 1) != 0)
                return -1;
        }
        if (sb_add(b, "\"", 1) != 0)
            return -1;
    } else if (sb_puts(b, value) != 0) {
        return -1;
    }
    return sb_puts(b, eol);
}

/*
 * Key of a "key = value" line, following config_load(): blank lines and
 * comments have none. Returns a pointer into line and the key length.
 */
static const char *line_key(const char *line, size_t len, size_t *klen)
{
    const char *p = line, *end = line + len, *eq;

    while (p < end && isspace((unsigned char)*p))
        p++;
    while (end > p && isspace((unsigned char)end[-1]))
        end--;
    if (p == end || *p == '#')
        return NULL;
    eq = memchr(p, '=', (size_t)(end - p));
    if (!eq)
        return NULL;
    end = eq;
    while (end > p && isspace((unsigned char)end[-1]))
        end--;
    *klen = (size_t)(end - p);
    return p;
}

int config_write_keys(const char *path, const char *const keys[],
                      const char *const values[], int n,
                      char *err, size_t errcap)
{
    char full[CONFIG_PATH_MAX], target[CONFIG_PATH_MAX];
    char dir[CONFIG_PATH_MAX], tmp[CONFIG_PATH_MAX];
    const char *open_path = path;
    strbuf_t in = { 0 }, out = { 0 };
    int matched[CONFIG_RULES_MAX * 8];
    const char *eol = "\n";
    struct stat st;
    int have_file = 0, fd = -1, rc = -1;
    size_t pos, i;

    tmp[0] = '\0';              /* no temporary file to unlink yet */
    if (err && errcap)
        err[0] = '\0';
    if (!keys || !values || n < 0) {
        set_err(err, errcap, "invalid arguments");
        return -1;
    }
    if (n == 0)
        return 0;
    if (n > (int)(sizeof matched / sizeof matched[0])) {
        set_err(err, errcap, "too many keys to save");
        return -1;
    }
    for (i = 0; i < (size_t)n; i++)
        matched[i] = 0;
    for (i = 0; i < (size_t)n; i++) {
        if (!keys[i] || !*keys[i]) {
            set_err(err, errcap, "invalid empty key");
            return -1;
        }
    }

    if (!open_path) {
        if (!config_path(NULL, full, sizeof full, err, errcap))
            return -1;
        open_path = full;
    }
    if (resolve_target(open_path, target, sizeof target, err, errcap) != 0)
        return -1;
    if (path_dir(target, dir, sizeof dir, err, errcap) != 0)
        return -1;
    if (mkdir_p(dir, err, errcap) != 0)
        return -1;
    /*
     * Inspect the resolved target before reading it: a device or directory
     * is refused, and a file owned by another uid is never opened for a
     * rewrite (this also avoids a misleading read error for it).
     */
    if (stat(target, &st) == 0) {
        if (!S_ISREG(st.st_mode)) {
            set_err(err, errcap, "%s: not a regular file", target);
            goto done;
        }
        if (st.st_uid != geteuid()) {
            set_err(err, errcap, "refusing to write %s: owned by uid %u",
                    target, (unsigned)st.st_uid);
            goto done;
        }
        have_file = 1;
    } else if (errno != ENOENT) {
        set_err(err, errcap, "%s: %s", target, strerror(errno));
        goto done;
    }
    if (read_whole(target, &in, err, errcap) != 0)
        return -1;

    /* Keep the line ending style of the file for replaced/appended lines. */
    for (pos = 0; pos + 1 < in.len; pos++)
        if (in.data[pos] == '\r' && in.data[pos + 1] == '\n') {
            eol = "\r\n";
            break;
        }

    /*
     * Walk the original line by line, keeping every byte that is not a
     * named key. The first line of a key becomes "key = value" (or vanishes
     * when value is NULL); later duplicates vanish too.
     */
    pos = 0;
    while (pos < in.len) {
        size_t start = pos, content_end, line_end, klen;
        const char *key;
        int hit = -1;

        while (pos < in.len && in.data[pos] != '\n')
            pos++;
        line_end = pos;
        if (pos < in.len)
            pos++;
        content_end = line_end;
        if (content_end > start && in.data[content_end - 1] == '\r')
            content_end--;
        key = line_key(in.data + start, content_end - start, &klen);
        if (key) {
            for (i = 0; i < (size_t)n; i++)
                if (strlen(keys[i]) == klen &&
                    memcmp(keys[i], key, klen) == 0) {
                    hit = (int)i;
                    break;
                }
        }
        if (hit < 0) {
            if (sb_add(&out, in.data + start, pos - start) != 0)
                goto oom;
            continue;
        }
        if (matched[hit]++) {
            continue;           /* a later duplicate: drop it */
        }
        if (values[hit]) {
            if (append_key_line(&out, keys[hit], values[hit], eol) != 0)
                goto oom;
        }
        /* value NULL: the first occurrence is dropped as well */
    }

    /* Keys that were not in the file go at the end. */
    for (i = 0; i < (size_t)n; i++) {
        if (matched[i] || !values[i])
            continue;
        if (out.len && out.data[out.len - 1] != '\n')
            if (sb_puts(&out, eol) != 0)
                goto oom;
        if (append_key_line(&out, keys[i], values[i], eol) != 0)
            goto oom;
    }

    /* Temp file in the same directory: mkstemp() never follows a symlink. */
    {
        int m = snprintf(tmp, sizeof tmp, "%s/.mtoprc.tmp.XXXXXX", dir);

        if (m < 0 || (size_t)m >= sizeof tmp) {
            set_err(err, errcap, "%s: path is too long", target);
            goto done;
        }
    }
    fd = mkstemp(tmp);
    if (fd < 0) {
        set_err(err, errcap, "cannot create a temporary file in %s: %s",
                dir, strerror(errno));
        goto done;
    }
    if (fchmod(fd, have_file ? (st.st_mode & 07777) : 0600) != 0) {
        set_err(err, errcap, "%s: %s", tmp, strerror(errno));
        goto done;
    }
    {
        size_t sent = 0;

        while (sent < out.len) {
            ssize_t w = write(fd, out.data + sent, out.len - sent);

            if (w < 0) {
                if (errno == EINTR)
                    continue;
                set_err(err, errcap, "%s: %s", target, strerror(errno));
                goto done;
            }
            sent += (size_t)w;
        }
    }
    if (fsync(fd) != 0) {
        set_err(err, errcap, "%s: %s", target, strerror(errno));
        goto done;
    }
    if (close(fd) != 0) {
        fd = -1;
        set_err(err, errcap, "%s: %s", target, strerror(errno));
        goto done;
    }
    fd = -1;
    if (rename(tmp, target) != 0) {
        set_err(err, errcap, "%s: %s", target, strerror(errno));
        goto done;
    }
    tmp[0] = '\0';

    /* Best effort: make the rename durable too. */
    {
        int dfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);

        if (dfd >= 0) {
            fsync(dfd);
            close(dfd);
        }
    }
    rc = 0;
    goto done;

oom:
    set_err(err, errcap, "out of memory");
done:
    if (fd >= 0)
        close(fd);
    if (rc != 0 && tmp[0])
        unlink(tmp);
    free(in.data);
    free(out.data);
    return rc;
}
