/* Rule parser: all offsets refer to the original input, starting at one. */
#define _GNU_SOURCE
#include "guard_internal.h"
#include "util.h"
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *const guard_metric_names[GM_METRIC_COUNT] = {
    "cpu", "rss", "mem", "threads", "fds", "io", "net",
    "memavail", "swap", "psi", "psi.cpu", "psi.mem", "psi.io",
    "stall.cpu", "stall.mem", "stall.io", "stall.mem.full", "stall.io.full"
};

int guard_metric_is_stall(int metric)
{
    return metric >= GM_STALL_CPU;
}

int guard_metric_stall_full(int metric)
{
    return metric == GM_STALL_MEM_FULL || metric == GM_STALL_IO_FULL;
}

/* /proc/pressure/<resource> for the metric, NULL when it is not a stall. */
const char *guard_metric_stall_resource(int metric)
{
    switch (metric) {
    case GM_STALL_CPU: return "cpu";
    case GM_STALL_MEM: case GM_STALL_MEM_FULL: return "memory";
    case GM_STALL_IO: case GM_STALL_IO_FULL: return "io";
    default: return NULL;
    }
}

/* Pressure file index used by PSI and stall metrics. */
int guard_metric_pressure(int metric)
{
    switch (metric) {
    case GM_STALL_CPU: case GM_PSI_CPU: return 0;
    case GM_PSI: case GM_PSI_MEM:
    case GM_STALL_MEM: case GM_STALL_MEM_FULL: return 1;
    case GM_PSI_IO: case GM_STALL_IO: case GM_STALL_IO_FULL: return 2;
    default: return -1;
    }
}

typedef struct { const char *text, *p; char *err; size_t cap; } parser_t;
static void blank(parser_t *p) { while (isspace((unsigned char)*p->p)) p->p++; }
static int fail(parser_t *p, const char *msg)
{
    if (p->cap) snprintf(p->err, p->cap, "column %zu: %s", (size_t)(p->p - p->text) + 1, msg);
    return -1;
}
static int word(parser_t *p, char *buf, size_t cap)
{
    const char *s;
    size_t n;
    blank(p); s = p->p;
    while (*p->p && !isspace((unsigned char)*p->p) &&
           *p->p != '>' && *p->p != '<' && *p->p != '=' &&
           strncmp(p->p, "->", 2)) p->p++;
    n = (size_t)(p->p - s);
    if (!n || n >= cap) return fail(p, "expected a word");
    memcpy(buf, s, n); buf[n] = 0;
    return 0;
}
static int keyword(parser_t *p, const char *s)
{
    size_t n = strlen(s);
    blank(p);
    if (strncmp(p->p, s, n) || (p->p[n] && !isspace((unsigned char)p->p[n]))) {
        char msg[80]; snprintf(msg, sizeof msg, "expected '%s'", s);
        return fail(p, msg);
    }
    p->p += n; return 0;
}
static int number(parser_t *p, double *out)
{
    char *end;
    blank(p);
    if (!isdigit((unsigned char)*p->p) && *p->p != '.') return fail(p, "expected a non-negative number");
    errno = 0; *out = strtod(p->p, &end);
    if (end == p->p || errno || !isfinite(*out) || *out < 0)
        return fail(p, "invalid or overflowing number");
    p->p = end; return 0;
}
static int duration(parser_t *p, double *out)
{
    if (number(p, out)) return -1;
    if (!strncmp(p->p, "ms", 2)) { *out /= 1000; p->p += 2; }
    else if (*p->p == 's') p->p++;
    else if (*p->p == 'm') { *out *= 60; p->p++; }
    else return fail(p, "expected duration unit s, ms or m");
    if (!isfinite(*out)) return fail(p, "duration overflow");
    return 0;
}
static int pid_value(parser_t *p, const char *s, int *out)
{
    char *end;
    unsigned long v;
    errno = 0; v = strtoul(s, &end, 10);
    if (!is_all_digits(s) || *end || errno || !v || v > INT_MAX)
        return fail(p, "expected a positive PID");
    *out = (int)v; return 0;
}
static int append(char *dst, size_t cap, const char *fmt, ...)
{
    va_list ap; size_t used = strlen(dst); int n;
    va_start(ap, fmt); n = vsnprintf(dst + used, cap - used, fmt, ap); va_end(ap);
    return n < 0 || (size_t)n >= cap - used ? -1 : 0;
}
int guard_parse(const char *text, guard_rule_t *r, char *err, size_t n)
{
    static const char *ops[] = {">", "<", ">=", "<="};
    static const char *actions[] = {"notify", "stop", "cont", "term", "kill", "exec", "snapshot"};
    parser_t p = { text ? text : "", text ? text : "", err, n };
    char sel[GUARD_TEXT_MAX], token[GUARD_TEXT_MAX], suffix[8] = "";
    const char *start, *opstart;
    double original;
    int i, stall, bad = 0;
    memset(r, 0, sizeof *r); r->largest = -1; r->enabled = 1; r->stall_fd = -1;
    if (n) err[0] = 0;
    if (strlen(p.text) >= GUARD_TEXT_MAX) return fail(&p, "rule is too long (maximum 255 bytes)");
    blank(&p); start = p.p;
    while (*p.p && !isspace((unsigned char)*p.p)) p.p++;
    size_t selector_len = (size_t)(p.p - start);
    if (!selector_len || selector_len >= sizeof sel) return fail(&p, "expected a selector");
    memcpy(sel, start, selector_len); sel[selector_len] = 0;
    if (!strncmp(sel, "pid:", 4)) {
        r->selector = GS_PID;
        p.p = start + 4; if (pid_value(&p, sel + 4, &r->pid)) return -1;
    } else if (!strncmp(sel, "children-of:", 12)) {
        r->selector = GS_CHILDREN;
        p.p = start + 12; if (pid_value(&p, sel + 12, &r->pid)) return -1;
    } else if (!strncmp(sel, "name:", 5) && sel[5]) {
        r->selector = GS_NAME; strcpy(r->name, sel + 5);
        if (!strcmp(r->name, "^") || !strcmp(r->name, "$") || !strcmp(r->name, "^$"))
            return fail(&p, "name pattern must not be empty");
    } else if (!strncmp(sel, "user:", 5)) {
        r->selector = GS_USER;
        if (user_lookup(sel + 5, &r->uid)) return fail(&p, "unknown user or invalid UID");
    } else if (!strncmp(sel, "cgroup:", 7)) {
        if (!sel[7]) return fail(&p, "cgroup path must not be empty");
        r->selector = GS_CGROUP; strcpy(r->name, sel + 7);
    } else if (!strcmp(sel, "system")) r->selector = GS_SYSTEM;
    else { p.p = start; return fail(&p, "expected pid:, name:, user:, children-of:, cgroup: or system"); }
    p.p = start + strlen(sel);
    blank(&p); start = p.p;
    if (word(&p, token, sizeof token)) return -1;
    for (i = 0; i < GM_METRIC_COUNT && strcmp(token, guard_metric_names[i]); i++) {}
    if (i == GM_METRIC_COUNT) { p.p = start; return fail(&p, "unknown metric"); }
    r->metric = i;
    stall = guard_metric_is_stall(i);
    if ((r->selector == GS_SYSTEM) != (i >= GM_MEMAVAIL)) {
        p.p = start; return fail(&p, "metric does not belong to this selector");
    }
    blank(&p); opstart = p.p;
    if (*p.p != '>' && *p.p != '<') return fail(&p, "expected >, <, >= or <=");
    r->op = *p.p++ == '>' ? GO_GT : GO_LT;
    if (*p.p == '=') { r->op += 2; p.p++; }
    if (stall && r->op != GO_GT) {
        p.p = opstart;
        return fail(&p, "stall triggers support only '>'");
    }
    if (number(&p, &r->threshold)) return -1;
    original = r->threshold;
    if (stall) {
        /* Threshold is stall time inside the window, in ms or us. It is
         * stored in ms so the UI and the log say "150ms". */
        if (!strncmp(p.p, "ms", 2)) { strcpy(suffix, "ms"); p.p += 2; }
        else if (!strncmp(p.p, "us", 2)) { r->threshold /= 1000; strcpy(suffix, "us"); p.p += 2; }
        else return fail(&p, "stall threshold must end in ms or us");
        r->info.duration = 1;      /* default window, "in 1s" */
    } else if (*p.p == '%') {
        if (!(i == GM_CPU || i == GM_MEM || i == GM_RSS || i == GM_MEMAVAIL || i == GM_SWAP))
            return fail(&p, "percent unit is not valid for this metric");
        r->percent = 1; strcpy(suffix, "%"); p.p++;
    } else if (strchr("KMGT", *p.p) && *p.p) {
        int power = *p.p == 'K' ? 1 : *p.p == 'M' ? 2 : *p.p == 'G' ? 3 : 4;
        if (!(i == GM_RSS || i == GM_MEMAVAIL || i == GM_SWAP || i == GM_IO || i == GM_NET))
            return fail(&p, "byte unit is not valid for this metric");
        suffix[0] = *p.p++; suffix[1] = 0;
        for (int k = 0; k < power; k++) r->threshold *= 1024;
    }
    if (!stall && !strncmp(p.p, "/s", 2)) {
        if (i != GM_IO && i != GM_NET) return fail(&p, "/s is only valid for io or net");
        strcat(suffix, "/s"); p.p += 2;
    }
    if (!isfinite(r->threshold)) return fail(&p, "threshold overflow");
    blank(&p);
    if (stall) {
        if (!strncmp(p.p, "for", 3) && isspace((unsigned char)p.p[3]))
            return fail(&p, "stall triggers use 'in WINDOW', not 'for'");
        if (!strncmp(p.p, "in", 2) && isspace((unsigned char)p.p[2])) {
            p.p += 2;
            if (duration(&p, &r->info.duration)) return -1;
            if (r->info.duration < .5 - 1e-9 || r->info.duration > 10 + 1e-9)
                return fail(&p, "stall window must be between 500ms and 10s");
        }
        blank(&p);
        if (!strncmp(p.p, "for", 3) && isspace((unsigned char)p.p[3]))
            return fail(&p, "stall triggers use 'in WINDOW', not 'for'");
    } else if (!strncmp(p.p, "for", 3) && isspace((unsigned char)p.p[3])) {
        p.p += 3; if (duration(&p, &r->info.duration)) return -1;
    }
    blank(&p);
    if (strncmp(p.p, "->", 2)) return fail(&p, "expected '->' after the threshold or duration");
    p.p += 2;
    blank(&p); start = p.p;
    if (word(&p, token, sizeof token)) return -1;
    if (!strcmp(token, "term,")) { r->action = GA_TERM; }
    else {
        for (i = 0; i <= GA_SNAPSHOT && strcmp(token, actions[i]); i++) {}
        if (i > GA_SNAPSHOT) { p.p = start; return fail(&p, "unknown action"); }
        r->action = i;
    }
    if (!strcmp(token, "term,")) {
        if (r->selector == GS_SYSTEM) return fail(&p, "escalation requires a process selector");
        if (keyword(&p, "kill") || keyword(&p, "after") || duration(&p, &r->escalate)) return -1;
        r->has_escalation = 1;
    } else if (r->action == GA_EXEC) {
        size_t used = 0;
        blank(&p);
        if (*p.p++ != '"') { p.p--; return fail(&p, "expected a quoted exec command"); }
        while (*p.p && *p.p != '"') {
            if (*p.p == '\\' && (p.p[1] == '"' || p.p[1] == '\\')) p.p++;
            r->command[used++] = *p.p++;
        }
        if (*p.p != '"') return fail(&p, "unterminated exec command");
        p.p++; r->command[used] = 0;
        if (!used) return fail(&p, "exec command must not be empty");
    } else if (r->selector == GS_SYSTEM && r->action != GA_NOTIFY && r->action != GA_SNAPSHOT) {
        if (r->action != GA_KILL && r->action != GA_TERM && r->action != GA_STOP)
            return fail(&p, "system action must be kill, term or stop largest rss|cpu");
        if (keyword(&p, "largest")) return -1;
        if (word(&p, token, sizeof token)) return -1;
        if (!strcmp(token, "rss")) r->largest = GM_RSS;
        else if (!strcmp(token, "cpu")) r->largest = GM_CPU;
        else return fail(&p, "expected rss or cpu after largest");
        blank(&p);
        if (!strncmp(p.p, "of", 2) && isspace((unsigned char)p.p[2])) {
            p.p += 2;
            if (word(&p, token, sizeof token)) return -1;
            if (strncmp(token, "user:", 5) || user_lookup(token + 5, &r->target_uid))
                return fail(&p, "expected of user:NAME or user:UID");
            r->target_user = 1;
        }
    }
    blank(&p);
    if (*p.p) return fail(&p, "unexpected trailing text");
    for (const char *q = p.text; *q; q++)
        if (*q == '\n' || *q == '\r' || ((unsigned char)*q < 32 && *q != '\t'))
            return fail(&p, "rule must be a single line");
    r->info.state = GUARD_IDLE;
    if (r->metric == GM_CPU || r->metric == GM_MEM || r->metric == GM_PSI ||
        r->metric == GM_PSI_CPU || r->metric == GM_PSI_MEM || r->metric == GM_PSI_IO)
        strcpy(r->info.unit, "%");
    else if (r->metric == GM_IO || r->metric == GM_NET)
        strcpy(r->info.unit, "B/s");
    else if (r->metric == GM_RSS || r->metric == GM_MEMAVAIL || r->metric == GM_SWAP)
        strcpy(r->info.unit, "B");
    else if (stall)
        strcpy(r->info.unit, "ms");
    else
        r->info.unit[0] = 0;
    if (stall)
        bad |= append(r->info.text, sizeof r->info.text, "%s %s %s %.12g%s in %.12gs -> %s",
                      sel, guard_metric_names[r->metric], ops[r->op], original, suffix,
                      r->info.duration, actions[r->action]);
    else
        bad |= append(r->info.text, sizeof r->info.text, "%s %s %s %.12g%s for %.12gs -> %s",
                      sel, guard_metric_names[r->metric], ops[r->op], original, suffix,
                      r->info.duration, actions[r->action]);
    if (r->has_escalation) bad |= append(r->info.text, sizeof r->info.text, ", kill after %.12gs", r->escalate);
    if (r->action == GA_EXEC) {
        bad |= append(r->info.text, sizeof r->info.text, " \"");
        for (const char *q = r->command; *q; q++) {
            if (*q == '"' || *q == '\\') bad |= append(r->info.text, sizeof r->info.text, "\\");
            bad |= append(r->info.text, sizeof r->info.text, "%c", *q);
        }
        bad |= append(r->info.text, sizeof r->info.text, "\"");
    }
    if (r->largest >= 0) {
        bad |= append(r->info.text, sizeof r->info.text, " largest %s", guard_metric_names[r->largest]);
        if (r->target_user) bad |= append(r->info.text, sizeof r->info.text, " of user:%u", (unsigned)r->target_uid);
    }
    if (bad) return fail(&p, "normalised rule exceeds 255 bytes");
    return 0;
}
