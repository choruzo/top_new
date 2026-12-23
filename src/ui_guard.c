/*
 * ui_guard.c - guard dialogs and ticks: the rule form, the ttl prompt,
 * removing a rule, the background guards and the periodic guard tick.
 *
 * Part of the user interface split out of ui.c; what the ui_*.c files
 * share is declared in ui_internal.h.
 */
#define _GNU_SOURCE

#include "ui_internal.h"

/* guard ticks and the launched test (mtop ... -- CMD) */
static double g_guard_next;     /* mono() of the next tick, 0 = none yet  */
static unsigned long g_guard_sig; /* what the guard panel showed           */
static int g_guard_hinted;

static char g_child_sum[256];

/* background guards (g) */
#define REMOTE_MAX 16
static guard_remote_t g_remote[REMOTE_MAX];
static int g_remote_pid;        /* the one picked in the list            */

/* ------------------------------------------------------------------ */
/* guard: rule form, ttl prompt, remove, background guards, ticks      */
/* ------------------------------------------------------------------ */

/* Rule templates (Tab in the form). With a process: its pid and twice its
 * RSS; without one, placeholders the user replaces. */
static const char *const TMPL_PID[] = {
    "pid:%d rss > %s for 5s -> term",
    "pid:%d rss > %s for 5s -> notify",
    "pid:%d cpu > 90%% for 10s -> notify",
    "pid:%d cpu > 90%% for 30s -> stop",
    "pid:%d mem > 50%% for 3s -> term, kill after 5s",
};
static const char *const TMPL_ANY[] = {
    "name:NAME rss > 1G for 5s -> term",
    "name:NAME cpu > 90% for 30s -> notify",
    "user:USER rss > 50% for 3s -> term, kill after 5s",
    "system memavail < 300M for 2s -> notify",
    "system memavail < 300M for 2s -> kill largest rss",
};
#define NTMPL 5

/* Twice rss, rounded up to a round figure: "600M", "2700M", "24G". */
static void rss_threshold(unsigned long long rss, char *b, size_t n)
{
    const unsigned long long M = 1ULL << 20, G = 1ULL << 30;
    unsigned long long t = rss * 2, step;

    if (t < M)
        t = M;
    if (t >= 10 * G) {
        snprintf(b, n, "%lluG", (t + G - 1) / G);
        return;
    }
    step = t >= G ? 100 * M : t >= 100 * M ? 10 * M : M;
    snprintf(b, n, "%lluM", (t + step - 1) / step * step / M);
}

/* "1h", "30m", "90s", "1.5s". */
static void fmt_ttl(char *b, size_t n, double secs)
{
    long v = (long)secs;

    if ((double)v != secs)
        snprintf(b, n, "%gs", secs);
    else if (v % 86400 == 0)
        snprintf(b, n, "%ldd", v / 86400);
    else if (v % 3600 == 0)
        snprintf(b, n, "%ldh", v / 3600);
    else if (v % 60 == 0)
        snprintf(b, n, "%ldm", v / 60);
    else
        snprintf(b, n, "%lds", v);
}

/* "3600", "90s", "30m", "2h", "1d"; 1 s to 7 days (as guard_ttl). */
static int parse_ttl(const char *t, double *out, char *err, size_t n)
{
    char *end;
    double v, mul = 1.0;

    while (*t == ' ')
        t++;
    if (!*t) {
        snprintf(err, n, "type a time: 3600, 90s, 30m, 2h or 1d");
        return -1;
    }
    v = strtod(t, &end);
    if (end == t || v != v) {
        snprintf(err, n, "not a number: '%.20s'", t);
        return -1;
    }
    switch (*end) {
    case 's': mul = 1.0; end++; break;
    case 'm': mul = 60.0; end++; break;
    case 'h': mul = 3600.0; end++; break;
    case 'd': mul = 86400.0; end++; break;
    default: break;
    }
    while (*end == ' ')
        end++;
    if (*end) {
        snprintf(err, n, "unexpected '%.20s' (units: s m h d)", end);
        return -1;
    }
    v *= mul;
    if (v < 1.0 || v > 604800.0) {
        snprintf(err, n, "the ttl must be between 1s and 7d");
        return -1;
    }
    *out = v;
    return 0;
}

/* Check the text as it is typed. */
void form_validate(void)
{
    g_form.err[0] = '\0';
    if (g_form.kind == FORM_TTL) {
        double v;

        g_form.ok = parse_ttl(g_edit, &v, g_form.err, sizeof g_form.err) == 0;
        return;
    }
    if (!g_edit[0]) {
        g_form.ok = 0;              /* not an error yet: shown as a hint */
        return;
    }
    g_form.ok = guard_check(g_edit, g_form.err, sizeof g_form.err) == 0;
    if (!g_form.ok && !g_form.err[0])
        snprintf(g_form.err, sizeof g_form.err, "not a valid rule");
}

void form_template(int dir)
{
    char thr[32], buf[GUARD_TEXT_MAX];

    g_form.tmpl = ((g_form.tmpl < 0 ? (dir > 0 ? -1 : 0) : g_form.tmpl) + dir
                   + NTMPL) % NTMPL;
    if (g_form.pid > 0) {
        rss_threshold(g_form.rss, thr, sizeof thr);
        snprintf(buf, sizeof buf, TMPL_PID[g_form.tmpl], g_form.pid, thr);
    } else {
        snprintf(buf, sizeof buf, "%s", TMPL_ANY[g_form.tmpl]);
    }
    edit_set(buf);
    form_validate();
}

void ui_rule_form(const proc_t *q)
{
    int nm = act_marks();

    memset(&g_form, 0, sizeof g_form);
    g_form.kind = FORM_RULE;
    g_form.multi = q && nm > 0;
    g_form.tmpl = -1;
    g_ecap = GUARD_TEXT_MAX;
    if (q) {
        g_form.pid = q->pid;
        g_form.rss = q->rss;
        if (nm > 0)
            snprintf(g_form.title, sizeof g_form.title,
                     "New rule for each of the %d marked processes", nm);
        else
            snprintf(g_form.title, sizeof g_form.title,
                     "New rule for %d (%.40s)", q->pid, q->comm);
        g_form.tmpl = NTMPL - 1;
        form_template(1);           /* the first template: rss -> term */
    } else {
        snprintf(g_form.title, sizeof g_form.title, "New guard rule");
        edit_set("");
        form_validate();
    }
    g_mode = MODE_FORM;
}

void ui_guard_detach_prompt(void)
{
    char t[32];
    int n = guard_count();

    if (n == 0) {
        ui_message("no rules to leave running (R on a process or a adds one)");
        return;
    }
    memset(&g_form, 0, sizeof g_form);
    g_form.kind = FORM_TTL;
    g_form.tmpl = -1;
    snprintf(g_form.title, sizeof g_form.title,
             "Leave %d rule%s running in the background for", n,
             n == 1 ? "" : "s");
    g_ecap = 32;
    fmt_ttl(t, sizeof t, g_guard_ttl);
    edit_set(t);
    form_validate();
    g_mode = MODE_FORM;
}

/* Enter in the rule form: one rule, or one per mark when the text still
 * starts with the "pid:N " it was opened with. */
static void form_add_rules(void)
{
    char sel[32], rule[GUARD_TEXT_MAX], err[160];
    size_t sl;
    int nm = g_form.multi ? marks_count() : 0, i, last = -1, ok = 0;

    snprintf(sel, sizeof sel, "pid:%d ", g_form.pid);
    sl = strlen(sel);
    if (g_form.pid > 0 && nm > 0 && strncmp(g_edit, sel, sl) == 0) {
        err[0] = '\0';
        for (i = 0; i < nm; i++) {
            const mark_t *m = marks_get(i);
            int idx;

            snprintf(rule, sizeof rule, "pid:%d %s", m->pid, g_edit + sl);
            idx = guard_add(rule, err, sizeof err);
            if (idx >= 0) {
                last = idx;
                ok++;
            } else {
                break;
            }
        }
        if (ok == 0) {
            snprintf(g_form.err, sizeof g_form.err, "%s", err);
            g_form.ok = 0;
            return;
        }
        if (ok < nm)
            ui_message("%d of %d rules added: %s", ok, nm, err);
        else
            ui_message("%d rules added, one per marked process%s", ok,
                       layout_shows_guard() ? ""
                       : " (add 'guard' to the layout to see them)");
    } else {
        last = guard_add(g_edit, err, sizeof err);
        if (last < 0) {
            snprintf(g_form.err, sizeof g_form.err, "%s", err);
            g_form.ok = 0;
            return;
        }
        ui_message("rule %d added%s%s", last + 1,
                   guard_dry_run() ? " (dry run: it only logs)" : "",
                   layout_shows_guard() ? ""
                   : "; add 'guard' to the layout to see it");
    }
    guard_panel_select(last);
    g_mode = MODE_LIST;
}

void form_accept(void)
{
    if (g_form.kind == FORM_RULE) {
        form_validate();
        if (!g_form.ok) {
            if (!g_form.err[0])
                snprintf(g_form.err, sizeof g_form.err, "the rule is empty");
            return;
        }
        form_add_rules();
        return;
    }
    {
        double ttl;
        char err[160], t[32];
        int pid;

        if (parse_ttl(g_edit, &ttl, g_form.err, sizeof g_form.err) != 0) {
            g_form.ok = 0;
            return;
        }
        g_mode = MODE_LIST;
        fmt_ttl(t, sizeof t, ttl);
        pid = guard_detach(ttl, err, sizeof err);
        if (pid < 0)
            ui_message("could not leave the rules running: %s", err);
        else
            ui_message("rules left to background guard %d for at most %s; "
                       "g in the guard panel lists it", pid, t);
    }
}

void draw_form(void)
{
    int w = g_cols - 2, h = 5, fw;
    rect_t box;
    const char *hint;

    if (w > 120)
        w = 120;
    box = (rect_t){ (g_cols - w) / 2, g_rows - 1 - h, w, h };
    draw_box(box, g_form.title);
    fw = box.w - 4;
    cv_fill((rect_t){ box.x + 2, box.y + 1, fw, 1 }, ' ',
            theme_style(ROLE_SELECTION_DIM));
    draw_field(box.x + 2, box.y + 1, fw, theme_style(ROLE_SELECTION_DIM));

    if (g_form.err[0])
        cv_text(box.x + 2, box.y + 2, fw, g_form.err,
                theme_style(ROLE_STATE_BAD));
    else if (g_form.ok)
        cv_text(box.x + 2, box.y + 2, fw,
                g_form.kind == FORM_TTL ? "ok: Enter leaves the rules running"
                : g_form.multi && marks_count() > 0 && g_form.pid > 0
                    ? "ok: Enter adds it for every marked process"
                    : "ok: Enter adds it", theme_style(ROLE_STATE_RUN));
    else
        cv_text(box.x + 2, box.y + 2, fw, "type a rule, or Tab for a template",
                theme_style(ROLE_DIM));

    if (g_form.kind == FORM_TTL) {
        hint = "s m h d units; it also ends when every process it matched is "
               "gone";
    } else {
        hint = "<selector> <metric> <op> <value> [for <time>] -> <action>"
               "   (see the README)";
    }
    cv_text(box.x + 2, box.y + 3, fw, hint, theme_style(ROLE_DIM));
}

void ui_guard_ask_remove(int i)
{
    guard_info_t g;

    if (guard_info(i, &g) != 0)
        return;
    g_ask.active = 1;
    g_ask.kind = ASK_RULE;
    g_ask.idx = i;
    snprintf(g_ask.text, sizeof g_ask.text, "%s", g.text);
}

void ask_answer(int yes)
{
    guard_info_t g;

    g_ask.active = 0;
    if (g_ask.kind != ASK_RULE) {
        profile_answer(yes);
        return;
    }
    if (!yes) {
        ui_message("rule kept");
        return;
    }
    if (guard_info(g_ask.idx, &g) != 0 || strcmp(g.text, g_ask.text) != 0) {
        ui_message("the rules changed meanwhile; nothing removed");
        return;
    }
    if (guard_remove(g_ask.idx) == 0)
        ui_message("rule removed: %s", g_ask.text);
    else
        ui_message("could not remove rule %d", g_ask.idx + 1);
}

void ui_guard_remote_menu(void)
{
    int n = guard_remote_list(g_remote, REMOTE_MAX), i;
    double now = (double)time(NULL);

    if (n <= 0) {
        const char *dir = guard_state_dir();

        if (dir[0])
            ui_message("no guards running in the background (%s)", dir);
        else
            ui_message("no guards running in the background");
        return;
    }
    g_menu.kind = MENU_GUARDS;
    g_menu.title = "Background guards";
    g_menu.scroll = 0;
    g_menu.jlen = 0;
    g_menu.n = 0;
    g_menu.sel = 0;
    for (i = 0; i < n; i++) {
        char label[128], left[16];
        double rem = g_remote[i].started + g_remote[i].ttl - now;

        fmt_ttl(left, sizeof left, rem > 0 ? (double)(long)rem : 0.0);
        snprintf(label, sizeof label, "%-7d %2d rule%s  %s left  %.30s",
                 g_remote[i].pid, g_remote[i].nrules,
                 g_remote[i].nrules == 1 ? " " : "s", left,
                 g_remote[i].nrules > 0 ? g_remote[i].rules[0] : "");
        menu_add(label, g_remote[i].pid, 0);
    }
    g_mode = MODE_MENU;
}

void remote_actions(int pid)
{
    g_remote_pid = pid;
    snprintf(g_menu.title_buf, sizeof g_menu.title_buf, "Guard %d", pid);
    g_menu.kind = MENU_GUARD_ACT;
    g_menu.title = g_menu.title_buf;
    g_menu.scroll = 0;
    g_menu.jlen = 0;
    g_menu.n = 0;
    g_menu.sel = 0;
    menu_add("Attach: stop it and bring its rules here", 1, 0);
    menu_add("Stop it", 2, 0);
    g_mode = MODE_MENU;
}

void remote_act(int what)
{
    char err[160];
    int before = guard_count();

    if (what == 1) {
        if (guard_remote_attach(g_remote_pid, err, sizeof err) == 0)
            ui_message("guard %d attached: %d rule%s back here", g_remote_pid,
                       guard_count() - before,
                       guard_count() - before == 1 ? "" : "s");
        else
            ui_message("could not attach guard %d: %s", g_remote_pid, err);
    } else if (what == 2) {
        if (guard_remote_stop(g_remote_pid, err, sizeof err) == 0)
            ui_message("guard %d stopped", g_remote_pid);
        else
            ui_message("could not stop guard %d: %s", g_remote_pid, err);
    }
}

int ui_guard_child(int *running, const char **summary)
{
    if (running)
        *running = g_child_running;
    if (summary)
        *summary = g_child_sum;
    return g_child_pid;
}

/* Rules to run or a launched test to wait for. */
static int guard_active(void)
{
    if (g_child_pid == 0 && guard_child_pid() > 0) {
        g_child_pid = guard_child_pid();
        g_child_running = 1;
    }
    return guard_count() > 0 || g_child_running;
}

double ui_guard_due(void)
{
    if (g_batch || !guard_active()) {
        g_guard_next = 0.0;
        return 0.0;
    }
    /* never ticked yet: due at once (any time in the past will do) */
    return g_guard_next > 0.0 ? g_guard_next : 1e-9;
}

void ui_guard_kick(void)
{
    /* Zero means "due now" for ui_guard_due(). */
    g_guard_next = 0.0;
}

/* "HH:MM:SS text" -> "text" (the status line has no room for the time). */
static const char *no_time(const char *line)
{
    if (strlen(line) > 9 && line[2] == ':' && line[5] == ':' && line[8] == ' ')
        return line + 9;
    return line;
}

int ui_guard_tick(double now)
{
    char ev[GUARD_LINE_MAX], last[GUARD_LINE_MAX];
    int nev = 0, redraw = 0;
    double next;

    if (!guard_active()) {
        g_guard_next = 0.0;
        return 0;
    }
    /* also with no rules while a launched test runs: the engine may
     * sample it there (peak RSS and CPU for its summary) */
    next = guard_tick(now);
    if (next <= now)                    /* no rules, or the engine is late */
        next = now + guard_interval();
    g_guard_next = next;

    while (guard_take_event(ev, sizeof ev)) {
        memcpy(last, ev, sizeof last);
        nev++;
    }
    if (nev == 1)
        ui_message("guard: %s", no_time(last));
    else if (nev > 1)
        ui_message("guard: %d events; last: %s", nev, no_time(last));
    redraw |= nev > 0;

    if (g_child_running &&
        guard_child_reaped(g_child_sum, sizeof g_child_sum)) {
        g_child_running = 0;
        if (!g_child_sum[0])
            snprintf(g_child_sum, sizeof g_child_sum, "exited");
        ui_message("test %d: %s (q quits)", g_child_pid, g_child_sum);
        redraw = 1;
    }

    if (!g_guard_hinted && guard_count() > 0) {
        g_guard_hinted = 1;
        if (!layout_shows_guard() && nev == 0) {
            ui_message("%d guard rule%s running; add 'guard' to the layout "
                       "to see them", guard_count(),
                       guard_count() == 1 ? "" : "s");
            redraw = 1;
        }
    }
    if (layout_shows_guard()) {
        unsigned long sig = guard_panel_signature(now);

        if (sig != g_guard_sig) {
            g_guard_sig = sig;
            redraw = 1;
        }
    }
    return redraw;
}
