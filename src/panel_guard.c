/*
 * panel_guard.c - the guard rules (phase 4): a status row (dry run, sample
 * interval, launched test), one row per rule with its state badge, how
 * many processes it matches and the worst current value, then the guard
 * log (newest last, scrollable with the wheel).
 *
 * Everything shown comes from guard.h (guard_info, guard_log_line...), so
 * the panel shows whatever the engine reports; with the contract stub the
 * rules simply stay IDLE.
 *
 * Keys while focused: Up/Down/Home/End/PgUp/PgDn select a rule, Space
 * switches it on and off, Del removes it (asks first), g lists background
 * guards. a, d and D work from any panel (keys.c).
 */
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <string.h>

#include "format.h"
#include "guard.h"
#include "layout.h"
#include "panel.h"
#include "term.h"
#include "theme.h"
#include "ui.h"
#include "util.h"

#define WORD_W   9              /* " PENDING "                          */
#define DETAIL_W 10             /* "12.3s/30s", "x12"                   */
#define MATCH_W  9              /* "12 procs", "no match"               */
#define WORST_W  20             /* "1023.5M pid 4194304"                */
#define LOG_PREF 4              /* log rows wanted in the default strip */
#define WHEEL_ROWS 3

/* ------------------------------------------------------------------ */
/* text of one rule row                                                */
/* ------------------------------------------------------------------ */

/* "5s", "0.5s", "2.5s", "90s", "12m". */
static void fmt_secs(char *b, size_t n, double s)
{
    if (s < 0.0)
        s = 0.0;
    if (s < 1.0 && s > 0.0)
        snprintf(b, n, "%.2gs", s);
    else if (s < 10.0 && (double)(long)s != s)
        snprintf(b, n, "%.1fs", s);
    else if (s < 600.0)
        snprintf(b, n, "%.0fs", s);
    else
        snprintf(b, n, "%.0fm", s / 60.0);
}

typedef struct {
    const char *word;           /* ARMED, PENDING ...  */
    int role;
    char detail[40];            /* "3.2s/5s", "x2"     */
    char match[24];
    char worst[40];
} row_text_t;

static void row_text(const guard_info_t *g, double now, row_text_t *t)
{
    t->detail[0] = t->match[0] = t->worst[0] = '\0';
    switch (g->state) {
    case GUARD_ARMED:
        t->word = "ARMED";
        t->role = ROLE_GUARD_ARMED;
        break;
    case GUARD_PENDING:
        {
            char a[16], b[16];

            fmt_secs(a, sizeof a, now - g->since);
            fmt_secs(b, sizeof b, g->duration);
            /* tenths are enough: one redraw per guard tick at most */
            snprintf(t->detail, sizeof t->detail, "%s/%s", a, b);
        }
        t->word = "PENDING";
        t->role = ROLE_GUARD_PENDING;
        break;
    case GUARD_FIRED:
        t->word = "FIRED";
        t->role = ROLE_GUARD_FIRED;
        break;
    case GUARD_DISABLED:
        t->word = "OFF";
        t->role = ROLE_DIM;
        break;
    default:
        t->word = "IDLE";
        t->role = ROLE_DIM;
        break;
    }
    if (g->fired > 0 && g->state != GUARD_PENDING)
        snprintf(t->detail, sizeof t->detail, "x%d", g->fired);

    if (g->state == GUARD_DISABLED) {
        snprintf(t->match, sizeof t->match, "-");
        return;
    }
    if (g->matched <= 0 && g->worst_pid <= 0 && g->state == GUARD_IDLE) {
        snprintf(t->match, sizeof t->match, "no match");
        return;
    }
    if (g->worst_pid == 0 && g->matched <= 0)
        snprintf(t->match, sizeof t->match, "system");
    else
        snprintf(t->match, sizeof t->match, "%d proc%s", g->matched,
                 g->matched == 1 ? "" : "s");

    {
        char v[24];

        if (strcmp(g->unit, "B") == 0 || strcmp(g->unit, "B/s") == 0) {
            fmt_size(v, sizeof v, g->value > 0.0
                                      ? (unsigned long long)g->value : 0ULL);
            if (g->unit[1])
                strcat(v, "/s");
        } else if (strcmp(g->unit, "%") == 0) {
            snprintf(v, sizeof v, g->value >= 100.0 ? "%.0f%%" : "%.1f%%",
                     g->value);
        } else {
            snprintf(v, sizeof v, "%.0f%s", g->value, g->unit);
        }
        if (g->worst_pid > 0)
            snprintf(t->worst, sizeof t->worst, "%s pid %d", v, g->worst_pid);
        else
            snprintf(t->worst, sizeof t->worst, "%s", v);
    }
}

/* ------------------------------------------------------------------ */
/* geometry                                                            */
/* ------------------------------------------------------------------ */

static int clampi(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

/* Title + status row + the rules + a few log lines. */
static int guard_pref_h(panel_t *p, const snapshot_t *s, int w)
{
    int n = guard_count(), logc = guard_log_count();

    (void)p; (void)s; (void)w;
    return 2 + (n > 0 ? n : 1) + (logc < LOG_PREF ? (logc > 0 ? logc : 1)
                                                   : LOG_PREF);
}

/* ------------------------------------------------------------------ */
/* drawing                                                             */
/* ------------------------------------------------------------------ */

static void status_row(rect_t r, int focused)
{
    int x = r.x + 1, xmax = r.x + r.w, y = r.y, running = 0, cpid;
    const char *sum = "";
    char buf[96];

    if (guard_dry_run())
        x += cv_text(x, y, xmax - x, " DRY RUN ", theme_style(ROLE_ALERT)) + 2;
    else
        x += cv_text(x, y, xmax - x, "acting", theme_style(ROLE_LABEL)) + 2;
    {
        char iv[16];

        fmt_secs(iv, sizeof iv, guard_interval());
        snprintf(buf, sizeof buf, "every %s", iv);
        x += cv_text(x, y, xmax - x, buf, theme_style(ROLE_DIM)) + 2;
    }
    cpid = ui_guard_child(&running, &sum);
    if (cpid > 0 && x < xmax) {
        snprintf(buf, sizeof buf, "test %d", cpid);
        x += cv_text(x, y, xmax - x, buf, theme_style(ROLE_LABEL)) + 1;
        if (running || !sum[0])
            x += cv_text(x, y, xmax - x, running ? "running" : "exited",
                         theme_style(running ? ROLE_STATE_RUN : ROLE_DIM)) + 2;
        else
            x += cv_text(x, y, xmax - x, sum, theme_style(ROLE_VALUE)) + 2;
    }
    if (focused) {
        static const char HINT[] =
            "Spc on/off  Del remove  a add  d dry run  D detach  g guards";
        int hw = cv_text_width(HINT);

        if (x + hw < xmax)
            cv_text(xmax - hw - 1, y, hw, HINT, theme_style(ROLE_DIM));
    }
}

/* Widths of the optional columns for the visible rows: as wide as their
 * widest text (0 = nobody has one), dropped when the rule text would get
 * fewer than RULE_MIN cells. */
#define RULE_MIN 28

typedef struct {
    int detail, match, worst;
} cols_t;

static guard_info_t g_rows_info[GUARD_RULES_MAX];
static row_text_t g_rows_text[GUARD_RULES_MAX];

static void fit_cols(int w, int first, int rows, cols_t *c)
{
    int i, fixed;

    c->detail = c->match = c->worst = 0;
    for (i = first; i < first + rows; i++) {
        const row_text_t *t = &g_rows_text[i];
        int dw = cv_text_width(t->detail), mw = cv_text_width(t->match);
        int ww = cv_text_width(t->worst);

        if (dw > c->detail) c->detail = dw;
        if (mw > c->match)  c->match = mw;
        if (ww > c->worst)  c->worst = ww;
    }
    if (c->detail > DETAIL_W) c->detail = DETAIL_W;
    if (c->match > MATCH_W)   c->match = MATCH_W;
    if (c->worst > WORST_W)   c->worst = WORST_W;
    fixed = 1 + WORD_W + 1 + (c->detail ? c->detail + 1 : 0);
    if (fixed + c->match + 1 + c->worst + 1 + RULE_MIN > w)
        c->worst = 0;
    if (fixed + c->match + 1 + RULE_MIN > w)
        c->match = 0;
}

static void rule_row(rect_t r, int y, int i, const cols_t *c, int selected,
                     int focused)
{
    const guard_info_t *g = &g_rows_info[i];
    const row_text_t *t = &g_rows_text[i];
    char word[16];
    int x = r.x + 1, xmax = r.x + r.w;
    style_t vs = theme_style(ROLE_VALUE), ds = theme_style(ROLE_DIM);

    snprintf(word, sizeof word, " %s ", t->word);
    cv_text(x, y, xmax - x, word, theme_style(t->role));
    x += WORD_W + 1;
    if (c->detail && x < xmax) {
        cv_text(x, y, c->detail, t->detail,
                theme_style(g->state == GUARD_PENDING ? ROLE_VALUE
                            : g->state == GUARD_FIRED ? ROLE_STATE_BAD
                            : ROLE_DIM));
        x += c->detail + 1;
    }
    if (c->match && x < xmax) {
        cv_text(x, y, c->match, t->match, g->matched > 0 ? vs : ds);
        x += c->match + 1;
    }
    if (c->worst && x < xmax) {
        cv_text(x, y, c->worst, t->worst, theme_style(ROLE_LABEL));
        x += c->worst + 1;
    }
    if (x < xmax)
        cv_text(x, y, xmax - x, g->text,
                g->state == GUARD_DISABLED ? ds : theme_style(ROLE_DEFAULT));
    if (selected)
        cv_restyle((rect_t){ r.x, y, r.w, 1 },
                   theme_style(focused ? ROLE_SELECTION : ROLE_SELECTION_DIM));
}

static void log_row(rect_t r, int y, const char *line)
{
    int x = r.x + 1, xmax = r.x + r.w;
    /* "HH:MM:SS " in dim, the event itself in the default colour */
    if (strlen(line) > 9 && line[2] == ':' && line[5] == ':' && line[8] == ' ') {
        char t[9];

        memcpy(t, line, 8);
        t[8] = '\0';
        x += cv_text(x, y, xmax - x, t, theme_style(ROLE_DIM)) + 1;
        line += 9;
    }
    if (x < xmax)
        cv_text(x, y, xmax - x, line, theme_style(ROLE_DEFAULT));
}

static void guard_draw(panel_t *p, const snapshot_t *s, rect_t r, int focused)
{
    int n = guard_count(), logc = guard_log_count(), avail, i, first;
    double now = mono();

    (void)s;
    p->rule_rows = 0;
    p->log_rows = 0;
    if (r.h <= 0 || r.w <= 2)
        return;
    status_row(r, focused);
    avail = r.h - 1;
    if (avail <= 0)
        return;

    p->sel_rule = n > 0 ? clampi(p->sel_rule, 0, n - 1) : 0;
    p->rule_y = r.y + 1;
    if (n == 0) {
        cv_text(r.x + 1, r.y + 1, r.w - 1,
                "no rules: R on a process, or a to type one",
                theme_style(ROLE_DIM));
        p->rule_rows = 0;
        avail--;
        first = r.y + 2;
    } else {
        /* rules first, but leave the log a couple of rows when it has lines */
        int keep = logc > 0 ? (logc < 2 ? logc : 2) : 0;
        int rows = clampi(n, 1, avail - keep > 1 ? avail - keep : 1);

        if (p->sel_rule < p->rule_first)
            p->rule_first = p->sel_rule;
        if (p->sel_rule >= p->rule_first + rows)
            p->rule_first = p->sel_rule - rows + 1;
        p->rule_first = clampi(p->rule_first, 0, n - rows);
        cols_t c;

        for (i = p->rule_first; i < p->rule_first + rows; i++) {
            if (guard_info(i, &g_rows_info[i]) != 0)
                memset(&g_rows_info[i], 0, sizeof g_rows_info[i]);
            row_text(&g_rows_info[i], now, &g_rows_text[i]);
        }
        fit_cols(r.w, p->rule_first, rows, &c);
        for (i = 0; i < rows; i++)
            rule_row(r, p->rule_y + i, p->rule_first + i, &c,
                     p->rule_first + i == p->sel_rule, focused);
        p->rule_rows = rows;
        avail -= rows;
        first = p->rule_y + rows;
    }
    if (avail <= 0)
        return;

    p->log_rows = avail;
    if (logc == 0) {
        cv_text(r.x + 1, first, r.w - 1, "log: no events yet",
                theme_style(ROLE_DIM));
        return;
    }
    p->log_off = clampi(p->log_off, 0, logc > avail ? logc - avail : 0);
    {
        int last = logc - p->log_off;           /* one past the newest shown */
        int start = last - avail > 0 ? last - avail : 0;

        for (i = start; i < last; i++)
            log_row(r, first + (i - start), guard_log_line(i));
    }
}

static void guard_info_text(panel_t *p, const snapshot_t *s, char *buf, size_t n)
{
    int nr = guard_count(), logc = guard_log_count();
    size_t len;

    (void)s;
    len = (size_t)snprintf(buf, n, "%d/%d rules", nr, GUARD_RULES_MAX);
    if (len < n && p->log_off > 0 && logc > 0)
        snprintf(buf + len, n - len, "  log %d lines up", p->log_off);
}

/* ------------------------------------------------------------------ */
/* keys and mouse                                                      */
/* ------------------------------------------------------------------ */

static void select_rule(panel_t *p, int i)
{
    int n = guard_count();

    if (n > 0)
        p->sel_rule = clampi(i, 0, n - 1);
}

static int guard_key(panel_t *p, const snapshot_t *s, int key)
{
    int n = guard_count(), page = p->rule_rows > 1 ? p->rule_rows : 1;
    guard_info_t g;

    (void)s;
    switch (key) {
    case 'j': case KEY_DOWN:  select_rule(p, p->sel_rule + 1); return UI_REQ_NONE;
    case 'k': case KEY_UP:    select_rule(p, p->sel_rule - 1); return UI_REQ_NONE;
    case KEY_PGDN:            select_rule(p, p->sel_rule + page); return UI_REQ_NONE;
    case KEY_PGUP:            select_rule(p, p->sel_rule - page); return UI_REQ_NONE;
    case KEY_HOME:            select_rule(p, 0); return UI_REQ_NONE;
    case 'G': case KEY_END:   select_rule(p, n - 1); return UI_REQ_NONE;
    case 'g':
        ui_guard_remote_menu();
        return UI_REQ_NONE;
    case ' ':
        if (n == 0 || guard_info(p->sel_rule, &g) != 0) {
            ui_message("no rule selected (a adds one)");
            return UI_REQ_NONE;
        }
        guard_set_enabled(p->sel_rule, g.state == GUARD_DISABLED);
        ui_message("rule %d %s: %s", p->sel_rule + 1,
                   g.state == GUARD_DISABLED ? "on" : "off", g.text);
        return UI_REQ_NONE;
    case KEY_DEL:
        if (n == 0) {
            ui_message("no rule to remove");
            return UI_REQ_NONE;
        }
        ui_guard_ask_remove(p->sel_rule);
        return UI_REQ_NONE;
    default:
        return -1;
    }
}

static int guard_mouse(panel_t *p, const snapshot_t *s, const term_mouse_t *m)
{
    (void)s;
    if (p->folded)
        return UI_REQ_NONE;
    if (m->button == MOUSE_WHEEL_UP || m->button == MOUSE_WHEEL_DOWN) {
        int up = m->button == MOUSE_WHEEL_UP;

        if (guard_log_count() > 0 && p->log_rows > 0)
            p->log_off += up ? WHEEL_ROWS : -WHEEL_ROWS;   /* clamped on draw */
        else
            select_rule(p, p->sel_rule + (up ? -1 : 1));
        if (p->log_off < 0)
            p->log_off = 0;
        return UI_REQ_NONE;
    }
    if (m->button != MOUSE_LEFT || !m->press)
        return UI_REQ_NONE;
    if (m->y >= p->rule_y && m->y < p->rule_y + p->rule_rows)
        select_rule(p, p->rule_first + m->y - p->rule_y);
    return UI_REQ_NONE;
}

/* ------------------------------------------------------------------ */
/* helpers for ui.c                                                    */
/* ------------------------------------------------------------------ */

static unsigned long hash_str(unsigned long h, const char *s)
{
    while (*s)
        h = (h ^ (unsigned char)*s++) * (unsigned long)1099511628211ULL;
    return (h ^ 0xffu) * (unsigned long)1099511628211ULL;      /* field separator */
}

unsigned long guard_panel_signature(double now)
{
    unsigned long h = (unsigned long)1469598103934665603ULL; /* FNV-1a; truncated on 32-bit */
    int i, n = guard_count(), logc = guard_log_count(), running = 0, cpid;
    const char *sum = "";
    char num[64];

    cpid = ui_guard_child(&running, &sum);
    snprintf(num, sizeof num, "%d %d %d %d %g %d", n, logc, guard_dry_run(),
             cpid, guard_interval(), running);
    h = hash_str(h, num);
    h = hash_str(h, sum);
    if (logc > 0)
        h = hash_str(h, guard_log_line(logc - 1));   /* the ring rotates */
    for (i = 0; i < n; i++) {
        guard_info_t g;
        row_text_t t;

        if (guard_info(i, &g) != 0)
            continue;
        row_text(&g, now, &t);
        h = hash_str(h, t.word);
        h = hash_str(h, t.detail);
        h = hash_str(h, t.match);
        h = hash_str(h, t.worst);
        h = hash_str(h, g.text);
    }
    return h;
}

void guard_panel_select(int i)
{
    int k;

    for (k = 0; k < layout_npanels(); k++) {
        panel_t *p = layout_panel(k);

        if (p->ops == &PANEL_GUARD) {
            p->sel_rule = i;
            p->log_off = 0;
        }
    }
}

const panel_ops_t PANEL_GUARD = {
    "guard", "Guard", 1, 1, 30, 2,
    guard_pref_h, NULL, guard_draw, guard_info_text, guard_key, NULL,
    guard_mouse, NULL,
};
