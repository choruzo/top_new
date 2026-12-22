/* Guard sampling and actions. Tables only grow when new identities arrive. */
#define _GNU_SOURCE
#include "guard_internal.h"
#include "netproc.h"
#include "procinfo.h"
#include "sysinfo.h"
#include "util.h"
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

typedef struct { double since, escalation; unsigned pending:1, fired:1, kill_pending:1, simulated:1; } evaluation_t;
typedef struct {
    proc_t p;
    unsigned long long ticks, io_bytes;
    double at, io_at, cpu, io, net;
    unsigned generation, io_generation, fd_generation, net_generation;
    uint32_t members;
    int used, have_cpu, have_io, have_net, ever, gone, uncertain, fds;
    evaluation_t eval[GUARD_RULES_MAX];
} sample_t;
static guard_rule_t rules[GUARD_RULES_MAX];
static int nrules, dry_run;
static double interval = GUARD_INTERVAL_DEFAULT, next_tick, next_scan;
static unsigned generation;
/* Direct-mapped tick cache: collisions only cause another read, never a
 * stale sample. This shares PID reads across overlapping selectors. */
static struct { int pid; unsigned generation; unsigned long long starttime; } pid_cache[256];
static int active_child(void) { return guard_child_status() < 0 ? guard_child_pid() : 0; }
static sample_t *table;
static size_t capacity, occupied;
static proc_list_t scan;
static int *queue;
static size_t queue_cap, queue_n;
static int *qseen;
static size_t qseen_cap;
static int *protected_pids, nprotected, protected_cap, protection_failed, own_pid;
static guard_kill_fn kill_fn;
static FILE *json_log;
static char logs[GUARD_LOG_MAX][GUARD_LINE_MAX];
static unsigned long long log_total, event_next;
static int alive_count, ever_matched;
static pid_t *retired;
static size_t nretired, retired_cap;
static void reap_helpers(void)
{
    for (size_t i = 0; i < nretired;) {
        pid_t rc = waitpid(retired[i], NULL, WNOHANG);
        if (rc > 0 || (rc < 0 && errno == ECHILD)) retired[i] = retired[--nretired];
        else i++;
    }
}
static void retire_helper(pid_t pid)
{
    if (pid <= 0) return;
    /* Removing a rule does not undo a command it already launched. Keep
     * its helper tracked for non-blocking reaping while mtop is alive. */
    if (waitpid(pid, NULL, WNOHANG) != 0) return;
    reap_helpers();
    if (nretired == retired_cap) {
        size_t nc = retired_cap ? retired_cap * 2 : 32;
        pid_t *np = realloc(retired, nc * sizeof *np);
        if (!np) { guard_log("helper cleanup: out of memory"); return; }
        retired = np; retired_cap = nc;
    }
    retired[nretired++] = pid;
}

/* ---- logging: the text ring and, optionally, JSON Lines ------------- */

static double wall_seconds(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_REALTIME, &ts) == 0)
        return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
    return (double)time(NULL);
}

/* Length of a valid UTF-8 sequence at p, or 0 when it is not valid. */
static int utf8_len(const unsigned char *p)
{
    unsigned char c = p[0];

    if (c < 0x80)
        return 1;
    if (c >= 0xc2 && c <= 0xdf)
        return (p[1] >= 0x80 && p[1] <= 0xbf) ? 2 : 0;
    if (c == 0xe0)
        return (p[1] >= 0xa0 && p[1] <= 0xbf &&
                p[2] >= 0x80 && p[2] <= 0xbf) ? 3 : 0;
    if ((c >= 0xe1 && c <= 0xec) || (c >= 0xee && c <= 0xef))
        return (p[1] >= 0x80 && p[1] <= 0xbf &&
                p[2] >= 0x80 && p[2] <= 0xbf) ? 3 : 0;
    if (c == 0xed)
        return (p[1] >= 0x80 && p[1] <= 0x9f &&
                p[2] >= 0x80 && p[2] <= 0xbf) ? 3 : 0;
    if (c == 0xf0)
        return (p[1] >= 0x90 && p[1] <= 0xbf &&
                p[2] >= 0x80 && p[2] <= 0xbf &&
                p[3] >= 0x80 && p[3] <= 0xbf) ? 4 : 0;
    if (c >= 0xf1 && c <= 0xf3)
        return (p[1] >= 0x80 && p[1] <= 0xbf &&
                p[2] >= 0x80 && p[2] <= 0xbf &&
                p[3] >= 0x80 && p[3] <= 0xbf) ? 4 : 0;
    if (c == 0xf4)
        return (p[1] >= 0x80 && p[1] <= 0x8f &&
                p[2] >= 0x80 && p[2] <= 0xbf &&
                p[3] >= 0x80 && p[3] <= 0xbf) ? 4 : 0;
    return 0;
}

/* Strings in the guard log follow RFC 8259 too. */
static void json_escape(FILE *f, const char *s)
{
    const unsigned char *p = (const unsigned char *)s;

    fputc('"', f);
    for (; *p; p++) {
        if (*p == '"' || *p == '\\') {
            fputc('\\', f);
            fputc((int)*p, f);
        } else if (*p < 0x20 || *p == 0x7f) {
            fprintf(f, "\\u%04x", *p);
        } else if (*p < 0x80) {
            fputc((int)*p, f);
        } else {
            int len = utf8_len(p);

            if (len) {
                fwrite(p, 1, (size_t)len, f);
                p += len - 1;
            } else {
                fputs("\\ufffd", f);
            }
        }
    }
    fputc('"', f);
}

int guard_json_active(void)
{
    return json_log != NULL;
}

void guard_json_event(const char *event, const char *rule, const char *action,
                      int have_pid, int pid, const char *comm,
                      int have_value, double value, const char *unit,
                      const char *message)
{
    if (!json_log)
        return;
    fprintf(json_log, "{\"time\":%.3f,\"rule\":", wall_seconds());
    json_escape(json_log, rule ? rule : "");
    fputs(",\"event\":", json_log);
    json_escape(json_log, event ? event : "info");
    fputs(",\"action\":", json_log);
    if (action)
        json_escape(json_log, action);
    else
        fputs("null", json_log);
    fputs(",\"pid\":", json_log);
    if (have_pid)
        fprintf(json_log, "%d", pid);
    else
        fputs("null", json_log);
    fputs(",\"comm\":", json_log);
    if (have_pid && comm)
        json_escape(json_log, comm);
    else
        fputs("null", json_log);
    fputs(",\"value\":", json_log);
    if (have_value && isfinite(value))
        fprintf(json_log, "%.10g", value);
    else
        fputs("null", json_log);
    fputs(",\"unit\":", json_log);
    json_escape(json_log, unit ? unit : "");
    fputs(",\"message\":", json_log);
    json_escape(json_log, message ? message : "");
    fputs("}\n", json_log);
    fflush(json_log);
}

static void format_text(char *line, size_t cap, const char *fmt, va_list ap)
{
    struct tm tm;
    time_t t = time(NULL);

    localtime_r(&t, &tm);
    strftime(line, 10, "%H:%M:%S ", &tm);
    vsnprintf(line + 9, cap > 9 ? cap - 9 : 0, fmt, ap);
    for (char *p = line + 9; *p; p++)
        if ((unsigned char)*p < 32 || *p == 127)
            *p = ' ';
}

static void ring_push(const char *line)
{
    char *dst = logs[log_total % GUARD_LOG_MAX];

    snprintf(dst, GUARD_LINE_MAX, "%s", line);
    log_total++;
    if (log_total - event_next > GUARD_LOG_MAX)
        event_next = log_total - GUARD_LOG_MAX;
}

/* A JSON line whose message is the usual timestamped text line. */
void guard_json_plain(const char *event, const char *message)
{
    char line[GUARD_LINE_MAX];
    struct tm tm;
    time_t t = time(NULL);

    if (!json_log)
        return;
    localtime_r(&t, &tm);
    strftime(line, 10, "%H:%M:%S ", &tm);
    snprintf(line + 9, GUARD_LINE_MAX - 9, "%s", message ? message : "");
    guard_json_event(event, NULL, NULL, 0, 0, NULL, 0, 0.0, "", line);
}

/* Text ring entry plus its JSON event. */
static void guard_log_event(const char *event, const char *action,
                            const guard_rule_t *r, const proc_t *p,
                            int have_value, double value, const char *unit,
                            const char *fmt, ...)
{
    char line[GUARD_LINE_MAX];
    va_list ap;

    va_start(ap, fmt);
    format_text(line, sizeof line, fmt, ap);
    va_end(ap);
    ring_push(line);
    guard_json_event(event, r ? r->info.text : NULL, action,
                     p != NULL, p ? p->pid : 0, p ? p->comm : NULL,
                     have_value, value, unit, line);
}

/* JSON only: pending/rearmed are not part of the text log ring. */
static void guard_json_rule(const char *event, const guard_rule_t *r,
                            const proc_t *p, int have_value, double value,
                            const char *text)
{
    char line[GUARD_LINE_MAX];

    if (!json_log)
        return;
    {
        struct tm tm;
        time_t t = time(NULL);
        char stamp[16];

        localtime_r(&t, &tm);
        strftime(stamp, sizeof stamp, "%H:%M:%S ", &tm);
        snprintf(line, sizeof line, "%s%s", stamp, text);
    }
    guard_json_event(event, r ? r->info.text : NULL, NULL,
                     p != NULL, p ? p->pid : 0, p ? p->comm : NULL,
                     have_value, value, r ? r->info.unit : "", line);
}

void guard_log(const char *fmt, ...)
{
    char line[GUARD_LINE_MAX];
    va_list ap;

    va_start(ap, fmt);
    format_text(line, sizeof line, fmt, ap);
    va_end(ap);
    ring_push(line);
    guard_json_event("info", NULL, NULL, 0, 0, NULL, 0, 0.0, "", line);
}

void guard_set_json_log(FILE *f)
{
    json_log = f;
}
int guard_log_count(void) { return log_total < GUARD_LOG_MAX ? (int)log_total : GUARD_LOG_MAX; }
const char *guard_log_line(int i)
{
    int n = guard_log_count();
    if (i < 0 || i >= n) return "";
    return logs[(log_total - (unsigned)n + (unsigned)i) % GUARD_LOG_MAX];
}
int guard_take_event(char *buf, size_t n)
{
    if (event_next == log_total) return 0;
    if (n) snprintf(buf, n, "%s", logs[event_next % GUARD_LOG_MAX]);
    event_next++; return 1;
}
void guard_protect(int pid)
{
    if (pid <= 0) return;
    for (int i = 0; i < nprotected; i++) if (protected_pids[i] == pid) return;
    if (nprotected == protected_cap) {
        int nc = protected_cap ? protected_cap * 2 : 32;
        int *np = realloc(protected_pids, (size_t)nc * sizeof *np);
        if (!np) { protection_failed = 1; return; }
        protected_pids = np; protected_cap = nc;
    }
    protected_pids[nprotected++] = pid;
}
int guard_pid_protected(int pid)
{
    if (protection_failed || pid <= 1 || pid == own_pid) return 1;
    for (int i = 0; i < nprotected; i++) if (pid == protected_pids[i]) return 1;
    return 0;
}
static int protected(const proc_t *p)
{
    return guard_pid_protected(p->pid) || (p->flags & PROC_F_KTHREAD);
}
void guard_after_fork(void)
{
    own_pid = getpid();
    for (int i = 0; i < nrules; i++) rules[i].exec_pid = 0;
    /* A detached guard must never share the parent's PSI trigger fds. */
    guard_close_triggers();
    nretired = 0;
}

void guard_init(void)
{
    int pid = getpid();
    own_pid = pid;
    if (sysconst()->hz <= 0) sysconst_init();
    guard_protect(1);
    while (pid > 1 && !protection_failed) {
        char path[64], buf[4096], *rp, state; int parent;
        guard_protect(pid);
        /* Protection always follows the real ancestry, including in tests. */
        snprintf(path, sizeof path, "/proc/%d/stat", pid);
        if (slurp(path, buf, sizeof buf) <= 0 || !(rp = strrchr(buf, ')')) ||
            sscanf(rp + 2, "%c %d", &state, &parent) != 2 || parent <= 0 || parent == pid) {
            protection_failed = 1;
            guard_log("cannot establish ancestry; signal actions are disabled");
            break;
        }
        pid = parent;
    }
    guard_protect(getppid());
}
static void stall_trigger_close(guard_rule_t *r);
static void rule_release(guard_rule_t *r)
{
    stall_trigger_close(r);
    free(r->stall_hist);
    r->stall_hist = NULL;
    r->stall_n = r->stall_head = 0;
    r->stall_tried = 0;
}
void guard_clear(void)
{
    for (int i = 0; i < nrules; i++) {
        retire_helper(rules[i].exec_pid);
        rule_release(rules + i);
    }
    nrules = 0; occupied = 0; memset(pid_cache, 0, sizeof pid_cache);
    if (table) memset(table, 0, capacity * sizeof *table);
    next_tick = next_scan = 0; alive_count = ever_matched = 0;
}
void guard_free(void)
{
    guard_clear(); free(table); table = NULL; capacity = 0;
    free(queue); queue = NULL; queue_cap = queue_n = 0;
    free(qseen); qseen = NULL; qseen_cap = 0;
    reap_helpers(); free(retired); retired = NULL; nretired = retired_cap = 0;
    proc_list_free(&scan); free(protected_pids); protected_pids = NULL;
    nprotected = protected_cap = protection_failed = own_pid = 0; generation = 0;
    log_total = event_next = 0; kill_fn = NULL; dry_run = 0;
    json_log = NULL;
    interval = GUARD_INTERVAL_DEFAULT; guard_bg_reset();
}
int guard_check(const char *text, char *err, size_t cap)
{
    guard_rule_t r; return guard_parse(text, &r, err, cap);
}
int guard_add(const char *text, char *err, size_t cap)
{
    static const char *const files[3] = {"cpu", "memory", "io"};
    guard_rule_t r;
    int pidx;
    if (guard_parse(text, &r, err, cap)) return -1;
    pidx = guard_metric_pressure(r.metric);
    if (pidx >= 0 && !guard_metric_is_stall(r.metric) && proc_root_is_procfs()) {
        char rel[32], buf[4096]; double psi;
        snprintf(rel, sizeof rel, "pressure/%s", files[pidx]);
        if (slurp_at(proc_root_fd(), rel, buf, sizeof buf) <= 0 ||
            !strstr(buf, "some avg10=") ||
            sscanf(strstr(buf, "some avg10="), "some avg10=%lf", &psi) != 1) {
            if (cap) snprintf(err, cap, "column 1: PSI for %s is unavailable in /proc/pressure/%s",
                              guard_metric_names[r.metric], files[pidx]);
            return -1;
        }
    }
    if (nrules == GUARD_RULES_MAX) {
        if (cap) snprintf(err, cap, "at most %d rules", GUARD_RULES_MAX);
        return -1;
    }
    if (guard_metric_is_stall(r.metric)) {
        r.stall_hist = calloc(GUARD_STALL_SAMPLES, sizeof *r.stall_hist);
        if (!r.stall_hist) {
            if (cap) snprintf(err, cap, "out of memory for the stall history");
            return -1;
        }
    }
    rules[nrules] = r; next_tick = next_scan = 0;
    return nrules++;
}
int guard_remove(int i)
{
    if (i < 0 || i >= nrules) return -1;
    retire_helper(rules[i].exec_pid);
    rule_release(rules + i);
    memmove(rules + i, rules + i + 1, (size_t)(nrules - i - 1) * sizeof *rules);
    for (size_t k = 0; k < capacity; k++) if (table[k].used) {
        sample_t *s = table + k;
        memmove(s->eval + i, s->eval + i + 1, (size_t)(nrules - i - 1) * sizeof *s->eval);
        memset(&s->eval[nrules - 1], 0, sizeof *s->eval);
        uint32_t low = i ? s->members & ((UINT32_C(1) << i) - 1) : 0;
        uint32_t high = i == 31 ? 0 : (s->members >> (i + 1)) << i;
        s->members = low | high;
    }
    nrules--; next_scan = 0; return 0;
}
int guard_count(void) { return nrules; }
int guard_info(int i, guard_info_t *out)
{
    if (i < 0 || i >= nrules || !out) return -1;
    *out = rules[i].info; return 0;
}
void guard_set_enabled(int i, int on)
{
    if (i < 0 || i >= nrules) return;
    rules[i].enabled = !!on;
    rules[i].info.state = on ? GUARD_IDLE : GUARD_DISABLED;
    rules[i].sys_pending = rules[i].sys_false = 0;
    if (!on) {
        stall_trigger_close(rules + i);
        rules[i].stall_tried = 0;
    }
    for (size_t k = 0; k < capacity; k++) {
        table[k].eval[i].pending = 0;
        if (!on) table[k].eval[i].kill_pending = 0;
    }
    next_tick = next_scan = 0;
}
void guard_set_dry_run(int on) { dry_run = !!on; }
int guard_dry_run(void) { return dry_run; }
void guard_set_interval(double s) { if (isfinite(s) && s >= .05 && s <= 60) { interval = s; next_tick = 0; } }
double guard_interval(void) { return interval; }
void guard_set_kill_fn(guard_kill_fn fn) { kill_fn = fn; }

static size_t hash(int pid, unsigned long long st, size_t cap)
{
    uint64_t x = st ^ (uint64_t)(unsigned)pid * UINT64_C(0x9e3779b97f4a7c15);
    x ^= x >> 30; x *= UINT64_C(0xbf58476d1ce4e5b9); x ^= x >> 27;
    return (size_t)x & (cap - 1);
}
/* Hard cap on table slots: dead identities are reclaimed first, and a
 * machine with more live identities than this logs and keeps monitoring
 * the ones already sampled instead of growing without bound. */
#define GUARD_TABLE_MAX 16384
static int has_pending_kill(const sample_t *s)
{
    for (int i = 0; i < nrules; i++)
        if (s->eval[i].kill_pending)
            return 1;
    return 0;
}
/* A row can go when its identity is gone, that is certain and no rule
 * still has an escalation waiting for it. */
static int reclaimable(const sample_t *s)
{
    return s->used && s->gone && !s->uncertain && !has_pending_kill(s);
}
static int table_resize(size_t nc, int drop_dead)
{
    sample_t *nt = calloc(nc, sizeof *nt);
    size_t kept = 0;
    if (!nt) {
        guard_log("sample table: out of memory");
        return -1;
    }
    for (size_t k = 0; k < capacity; k++)
        if (table[k].used) {
            size_t i;
            if (drop_dead && reclaimable(table + k))
                continue;
            i = hash(table[k].p.pid, table[k].p.starttime, nc);
            while (nt[i].used)
                i = (i + 1) & (nc - 1);
            nt[i] = table[k];
            kept++;
        }
    free(table);
    table = nt;
    capacity = nc;
    occupied = kept;
    return 0;
}
static void table_compact(void)
{
    size_t dead = 0, live, nc = 128;

    for (size_t k = 0; k < capacity; k++)
        if (reclaimable(table + k))
            dead++;
    if (!dead)
        return;
    live = occupied - dead;
    while (nc < (live + 1) * 2 && nc < GUARD_TABLE_MAX)
        nc <<= 1;
    if (nc > GUARD_TABLE_MAX)
        nc = GUARD_TABLE_MAX;
    if (nc <= live)           /* cannot happen with slots <= cap, be safe */
        return;
    table_resize(nc, 1);
}
/* Keep short-lived name/user/system matches from growing the table forever. */
static void table_maybe_compact(void)
{
    size_t dead = 0;

    if (!capacity)
        return;
    for (size_t k = 0; k < capacity; k++)
        if (reclaimable(table + k))
            dead++;
    if (!dead)
        return;
    if ((dead >= 32 && dead * 4 >= occupied) ||
        (capacity >= GUARD_TABLE_MAX && (occupied + 1) * 10 > capacity * 7))
        table_compact();
}
size_t guard_table_capacity(void) { return capacity; }
size_t guard_table_used(void) { return occupied; }
static sample_t *lookup(const proc_t *p)
{
    size_t i;

    if (!capacity) {
        if (table_resize(128, 0))
            return NULL;
    } else if ((occupied + 1) * 10 > capacity * 7) {
        size_t nc = capacity * 2;
        if (nc > GUARD_TABLE_MAX)
            nc = GUARD_TABLE_MAX;
        if (nc > capacity) {
            if (table_resize(nc, 0))
                return NULL;
        } else {
            /* At the hard cap: reclaim dead rows, never evict live ones. */
            table_compact();
            if ((occupied + 1) * 10 > capacity * 7) {
                guard_log("sample table: hard limit reached; skipping process");
                return NULL;
            }
        }
    }
    i = hash(p->pid, p->starttime, capacity);
    while (table[i].used && (table[i].p.pid != p->pid || table[i].p.starttime != p->starttime)) i = (i + 1) & (capacity - 1);
    if (!table[i].used) { table[i].used = 1; table[i].p = *p; occupied++; }
    return table + i;
}
static sample_t *sample(const proc_t *p, double now)
{
    sample_t *s = lookup(p);
    unsigned long long ticks = p->utime + p->stime;
    if (!s) return NULL;
    unsigned slot = (unsigned)p->pid % 256;
    pid_cache[slot].pid = p->pid; pid_cache[slot].generation = generation; pid_cache[slot].starttime = p->starttime;
    if (s->generation == generation) return s;
    s->have_cpu = s->generation && now > s->at && ticks >= s->ticks;
    s->cpu = s->have_cpu ? 100.0 * (double)(ticks - s->ticks) / (double)sysconst()->hz / (now - s->at) : 0;
    s->gone = s->uncertain = 0; s->ticks = ticks; s->at = now; s->p = *p; s->p.pcpu = s->cpu; s->generation = generation;
    if (p->pid == active_child()) guard_child_sample(&s->p);
    return s;
}
static sample_t *sample_pid(int pid, double now)
{
    proc_t p; unsigned slot = (unsigned)pid % 256;
    if (pid_cache[slot].pid == pid && pid_cache[slot].generation == generation) {
        if (!pid_cache[slot].starttime) return NULL;
        memset(&p, 0, sizeof p); p.pid = pid; p.starttime = pid_cache[slot].starttime;
        return lookup(&p);
    }
    if (read_one_proc_ex(pid, &p, 0) || p.state == 'Z' || p.state == 'X') {
        pid_cache[slot].pid = pid; pid_cache[slot].generation = generation; pid_cache[slot].starttime = 0;
        return NULL;
    }
    return sample(&p, now);
}
static int name_matches(const char *pattern, const char *comm)
{
    size_t n = strlen(pattern), clen = strlen(comm);
    int left = pattern[0] == '^', right = n && pattern[n-1] == '$';
    pattern += left; n -= (size_t)(left + right);
    if (clen < n) return 0;
    if (left) return !strncasecmp(pattern, comm, n) && (!right || clen == n);
    if (right) return !strncasecmp(pattern, comm + clen - n, n);
    for (size_t i = 0; i + n <= clen; i++) if (!strncasecmp(pattern, comm + i, n)) return 1;
    return 0;
}
static int matches(const guard_rule_t *r, const proc_t *p)
{
    if (r->selector == GS_PID) return r->pid == p->pid;
    if (r->selector == GS_NAME) return name_matches(r->name, p->comm);
    if (r->selector == GS_USER) return r->uid == p->uid;
    if (r->selector == GS_CGROUP) return cgroup_match(p->pid, p->starttime, r->name);
    if (r->selector == GS_SYSTEM && r->largest >= 0)
        return !protected(p) && (!r->target_user || r->target_uid == p->uid);
    return 0;
}
/* Membership set for the descendant walk: open addressing keyed by pid,
 * so push_pid() stays O(1) instead of scanning the queue every time. */
static size_t queue_hash(int pid, size_t cap)
{
    uint64_t x = (uint64_t)(unsigned)pid * UINT64_C(0x9e3779b97f4a7c15);
    x ^= x >> 30; x *= UINT64_C(0xbf58476d1ce4e5b9); x ^= x >> 27;
    return (size_t)x & (cap - 1);
}
static int queue_seen_reserve(size_t need)
{
    size_t nc;
    int *ns;

    if (qseen_cap && need * 10 <= qseen_cap * 7)
        return 0;
    nc = qseen_cap ? qseen_cap : 128;
    while (need * 10 > nc * 7)
        nc *= 2;
    ns = calloc(nc, sizeof *ns);
    if (!ns)
        return -1;
    for (size_t k = 0; k < queue_n; k++) {
        size_t i = queue_hash(queue[k], nc);
        while (ns[i])
            i = (i + 1) & (nc - 1);
        ns[i] = queue[k];
    }
    free(qseen);
    qseen = ns;
    qseen_cap = nc;
    return 0;
}
static int queue_seen_add(int pid)
{
    size_t i;

    if (queue_seen_reserve(queue_n + 1))
        return -1;
    i = queue_hash(pid, qseen_cap);
    while (qseen[i]) {
        if (qseen[i] == pid)
            return 0;
        i = (i + 1) & (qseen_cap - 1);
    }
    qseen[i] = pid;
    return 1;
}
static int push_pid(int pid)
{
    int fresh;

    if (pid <= 0) return 0;
    fresh = queue_seen_add(pid);
    if (fresh <= 0) return fresh;
    if (queue_n == queue_cap) {
        size_t nc = queue_cap ? queue_cap * 2 : 64;
        int *nq = realloc(queue, nc * sizeof *nq);
        if (!nq) return -1;
        queue = nq; queue_cap = nc;
    }
    queue[queue_n++] = pid; return 0;
}
/* getdents avoids opendir's allocation on every tick. */
struct guard_dirent { unsigned long long ino; long long off; unsigned short len; unsigned char type; char name[]; };
static void read_children_file(int pid, const char *tid)
{
    char rel[64], buf[4096]; int fd; ssize_t n; unsigned long v = 0;
    snprintf(rel, sizeof rel, "%d/task/%s/children", pid, tid);
    fd = openat(proc_root_fd(), rel, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    while ((n = read(fd, buf, sizeof buf)) > 0) {
        for (ssize_t i = 0; i < n; i++) {
            if (isdigit((unsigned char)buf[i])) { if (v <= 214748364UL) v = v * 10 + (unsigned)(buf[i] - '0'); }
            else { if (v <= 2147483647UL) push_pid((int)v); v = 0; }
        }
    }
    if (v && v <= 2147483647UL) push_pid((int)v);
    close(fd);
}
static void descendants(int pid, uint32_t mask, double now)
{
    queue_n = 0;
    if (qseen && qseen_cap) memset(qseen, 0, qseen_cap * sizeof *qseen);
    if (push_pid(pid)) return;
    for (size_t q = 0; q < queue_n; q++) {
        char rel[64]; _Alignas(8) char buf[8192]; int fd; long n;
        int current = queue[q];
        sample_t *s = sample_pid(current, now);
        if (!s) continue;
        if (q) s->members |= mask;
        snprintf(rel, sizeof rel, "%d/task", current);
        fd = openat(proc_root_fd(), rel, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd < 0) continue;
        while ((n = syscall(SYS_getdents64, fd, buf, sizeof buf)) > 0) {
            for (long off = 0; off < n;) {
                struct guard_dirent *de = (void *)(buf + off);
                if (de->len < offsetof(struct guard_dirent, name) + 1 || off + de->len > n) break;
                off += de->len;
                if (is_all_digits(de->name)) read_children_file(current, de->name);
            }
        }
        close(fd);
    }
}
static char *field_line(char *buf, const char *name)
{
    size_t n = strlen(name);
    for (char *p = buf; p; ) {
        if (!strncmp(p, name, n)) return p;
        p = strchr(p, '\n'); if (p) p++;
    }
    return NULL;
}
static int io_value(sample_t *s, double now)
{
    char rel[64], buf[4096], *rd, *wr;
    unsigned long long a, b;
    if (s->io_generation == generation) return s->have_io;
    int have_previous = s->io_generation && s->io_generation + 1 == generation;
    s->io_generation = generation;
    snprintf(rel, sizeof rel, "%d/io", s->p.pid);
    if (slurp_at(proc_root_fd(), rel, buf, sizeof buf) <= 0 ||
        !(rd = field_line(buf, "read_bytes:")) || !(wr = field_line(buf, "write_bytes:")) ||
        sscanf(rd, "read_bytes: %llu", &a) != 1 || sscanf(wr, "write_bytes: %llu", &b) != 1 ||
        a > UINT64_MAX - b) {
        s->have_io = 0; s->io_at = -1; return 0;
    }
    a += b;
    s->have_io = have_previous && s->io_at >= 0 && now > s->io_at && a >= s->io_bytes;
    s->io = s->have_io ? (double)(a - s->io_bytes) / (now - s->io_at) : 0;
    s->io_bytes = a; s->io_at = now;
    return s->have_io;
}
static int send_checked(const proc_t *p, int sig)
{
    proc_t fresh;
    if (protected(p) || read_one_proc_ex(p->pid, &fresh, 0) ||
        fresh.starttime != p->starttime || protected(&fresh)) { errno = ESRCH; return -1; }
    if (kill_fn) {
        if (proc_starttime(p->pid) != p->starttime) { errno = ESRCH; return -1; }
        return kill_fn(p->pid, p->starttime, sig);
    }
    /* A synthetic proc root must never authorize a real signal. */
    if (!proc_root_is_procfs()) { errno = EPERM; return -1; }
    return proc_signal_checked(p->pid, p->starttime, sig);
}
static guard_snapshot_fn snapshot_fn;
void guard_set_snapshot_fn(guard_snapshot_fn fn) { snapshot_fn = fn; }
int guard_wants_snapshot(void)
{
    for (int i = 0; i < nrules; i++)
        if (rules[i].action == GA_SNAPSHOT) return 1;
    return 0;
}
static const char *action_name(int a)
{
    static const char *names[] = {"notify", "stop", "cont", "term", "kill", "exec", "snapshot"};
    return names[a];
}
static void quantity(char *buf, size_t cap, double value, const char *unit)
{
    if (!strcmp(unit, "B") || !strcmp(unit, "B/s")) {
        static const char *suffix[] = {"B", "K", "M", "G", "T", "P", "E"};
        int power = 0;
        while (value >= 1024 && power < 6) { value /= 1024; power++; }
        snprintf(buf, cap, "%.3g%s%s", value, suffix[power], !strcmp(unit, "B/s") ? "/s" : "");
    } else snprintf(buf, cap, "%.4g%s", value, unit);
}
static int action(guard_rule_t *r, const proc_t *p, double value)
{
    static const int signals[] = {0, SIGSTOP, SIGCONT, SIGTERM, SIGKILL, 0, 0};
    char context[100]; int pid = p ? p->pid : 0;
    if (r->action != GA_NOTIFY && r->action != GA_EXEC && r->action != GA_SNAPSHOT && (!p || protected(p))) return 0;
    if (r->action == GA_EXEC && r->exec_pid) return 0;
    snprintf(context, sizeof context, "%s %d (%s)", action_name(r->action), pid, p ? p->comm : "system");
    if (!dry_run && r->action == GA_EXEC) {
        pid_t child = fork();
        if (child < 0) { guard_log_event("error", action_name(r->action), r, p, 0, 0, r->info.unit, "exec failed: %s", strerror(errno)); return 0; }
        if (!child) {
            char number[64]; int fd;
            guard_close_triggers();
            setpgid(0, 0);
            snprintf(number, sizeof number, "%d", pid); setenv("MTOP_PID", number, 1);
            snprintf(number, sizeof number, "%.12g", value); setenv("MTOP_VALUE", number, 1);
            setenv("MTOP_RULE", r->info.text, 1);
            /* Do not let a helper write into the interactive terminal. */
            fd = open("/dev/null", O_RDWR);
            if (fd >= 0) { dup2(fd, 0); dup2(fd, 1); dup2(fd, 2); if (fd > 2) close(fd); }
            execl("/bin/sh", "sh", "-c", r->command, (char *)NULL); _exit(127);
        }
        setpgid(child, child); r->exec_pid = child;
    } else if (!dry_run && r->action == GA_SNAPSHOT) {
        char path[4096] = "not available here";
        if (!snapshot_fn || snapshot_fn(path, sizeof path)) {
            /* counts as handled: a full disk must not be retried every tick */
            guard_log_event("error", "snapshot", r, p, 0, 0, r->info.unit, "snapshot failed: %s", path);
            return 1;
        }
        const char *file = strrchr(path, '/');
        guard_log("snapshot file: %s", file ? file + 1 : path);
    } else if (!dry_run && signals[r->action] && send_checked(p, signals[r->action])) {
        guard_log_event("error", action_name(r->action), r, p, 1, value, r->info.unit, "%s failed: %s", context, strerror(errno)); return 0;
    }
    /* The complete, normalised condition is available in guard_info(). */
    static const char *ops[] = {">", "<", ">=", "<="};
    char current[32], limit[32];
    quantity(current, sizeof current, value, r->info.unit);
    quantity(limit, sizeof limit, r->threshold, r->percent ? "%" : r->info.unit);
    guard_log_event(dry_run ? "would_fire" : "fired", action_name(r->action),
                    r, p, 1, value, r->info.unit,
                    "%s%s %s %s %s %s %s %.4gs", dry_run ? "would " : "", context,
                    guard_metric_names[r->metric], current, ops[r->op], limit,
                    guard_metric_is_stall(r->metric) ? "in" : "for", r->info.duration);
    r->info.fired++; return 1;
}
static int compare(double value, double threshold, int op)
{
    return op == GO_GT ? value > threshold : op == GO_LT ? value < threshold :
           op == GO_GE ? value >= threshold : value <= threshold;
}
static void evaluate(guard_rule_t *r, evaluation_t *e, const proc_t *p,
                     double v, double threshold, double now)
{
    if (!isfinite(v) || !isfinite(threshold)) { e->pending = 0; return; }
    if (!compare(v, threshold, r->op)) { e->pending = 0; return; }
    if (e->fired) return;
    if (!e->pending) {
        char text[GUARD_TEXT_MAX + 16];

        e->pending = 1; e->since = now;
        snprintf(text, sizeof text, "pending: %.240s", r->info.text);
        guard_json_rule("pending", r, p, 1, v, text);
    }
    if (r->info.state != GUARD_PENDING || e->since < r->info.since) r->info.since = e->since;
    r->info.state = GUARD_PENDING;
    if (now - e->since + 1e-9 >= r->info.duration && action(r, p, v)) {
        e->fired = 1; e->pending = 0;
        if (r->has_escalation) { e->escalation = now + r->escalate; e->kill_pending = 1; e->simulated = dry_run; }
        r->info.state = GUARD_FIRED;
    }
}
int guard_alive(void) { return ever_matched && !alive_count; }

enum { HAVE_TOTAL = 1, HAVE_AVAIL = 2, HAVE_SWAP_TOTAL = 4, HAVE_SWAP_FREE = 8 };
static unsigned memory_sample(meminfo_t *m)
{
    char buf[16384], *line; unsigned flags = 0;
    if (slurp_at(proc_root_fd(), "meminfo", buf, sizeof buf) <= 0) return 0;
    for (line = buf; line && *line;) {
        char *end = strchr(line, '\n'); unsigned long long value;
        if (end) *end++ = 0;
        if (sscanf(line, "MemTotal: %llu kB", &value) == 1) { m->total = value; flags |= HAVE_TOTAL; }
        else if (sscanf(line, "MemAvailable: %llu kB", &value) == 1) { m->avail = value; flags |= HAVE_AVAIL; }
        else if (sscanf(line, "SwapTotal: %llu kB", &value) == 1) { m->swap_total = value; flags |= HAVE_SWAP_TOTAL; }
        else if (sscanf(line, "SwapFree: %llu kB", &value) == 1) { m->swap_free = value; flags |= HAVE_SWAP_FREE; }
        line = end;
    }
    return flags;
}
/* ---- PSI: one read per resource per tick, shared by psi.* and stall.* -- */
typedef struct {
    int have_some, have_full;
    double some10;
    unsigned long long some_total, full_total;
} pressure_t;
static pressure_t tick_pressure[3];
static unsigned tick_pressure_ready;
static const char *const pressure_files[3] = {"cpu", "memory", "io"};

static int pressure_parse(const char *buf, pressure_t *p)
{
    const char *line = buf;

    memset(p, 0, sizeof *p);
    while (line && *line) {
        char kind[8];
        double a, b, c;
        unsigned long long total;
        const char *end = strchr(line, '\n');

        if (sscanf(line, "%7s avg10=%lf avg60=%lf avg300=%lf total=%llu",
                   kind, &a, &b, &c, &total) == 5) {
            if (!strcmp(kind, "some")) {
                p->have_some = 1; p->some10 = a; p->some_total = total;
            } else if (!strcmp(kind, "full")) {
                p->have_full = 1; p->full_total = total;
            }
        }
        line = end ? end + 1 : NULL;
    }
    return p->have_some || p->have_full;
}

static const pressure_t *pressure_current(int idx)
{
    char rel[32], buf[4096];

    if (idx < 0 || idx > 2)
        return NULL;
    if (!(tick_pressure_ready & (1u << (unsigned)idx))) {
        tick_pressure_ready |= 1u << (unsigned)idx;
        memset(&tick_pressure[idx], 0, sizeof tick_pressure[idx]);
        snprintf(rel, sizeof rel, "pressure/%s", pressure_files[idx]);
        if (slurp_at(proc_root_fd(), rel, buf, sizeof buf) > 0)
            pressure_parse(buf, &tick_pressure[idx]);
    }
    return &tick_pressure[idx];
}

/* ---- stall triggers: kernel PSI trigger, or the "total=" fallback ----- */
static guard_stall_sample_t *stall_hist_at(guard_rule_t *r, unsigned i)
{
    return &r->stall_hist[(r->stall_head + i) % GUARD_STALL_SAMPLES];
}

static void stall_hist_push(guard_rule_t *r, double now, unsigned long long total)
{
    if (!r->stall_hist)
        return;
    if (r->stall_n < GUARD_STALL_SAMPLES) {
        stall_hist_at(r, r->stall_n)->at = now;
        stall_hist_at(r, r->stall_n)->total = total;
        r->stall_n++;
    } else {
        /* Full: overwrite the oldest and move the head forward. */
        r->stall_hist[r->stall_head].at = now;
        r->stall_hist[r->stall_head].total = total;
        r->stall_head = (r->stall_head + 1) % GUARD_STALL_SAMPLES;
    }
}

/* Newest sample not after `when` (history is in time order). */
static int stall_ref(guard_rule_t *r, double when, unsigned long long *out)
{
    int found = 0;
    unsigned long long total = 0;

    for (unsigned i = 0; i < r->stall_n; i++) {
        guard_stall_sample_t *s = stall_hist_at(r, i);

        if (s->at <= when + 1e-9) { total = s->total; found = 1; }
    }
    if (found) *out = total;
    return found;
}

static void stall_trigger_drain(guard_rule_t *r)
{
    struct pollfd p;
    char buf[512];

    if (r->stall_fd < 0)
        return;
    p.fd = r->stall_fd; p.events = POLLPRI; p.revents = 0;
    if (poll(&p, 1, 0) > 0 && p.revents)
        while (read(r->stall_fd, buf, sizeof buf) > 0) {}
}

static void stall_trigger_close(guard_rule_t *r)
{
    if (r->stall_fd >= 0) {
        close(r->stall_fd);
        r->stall_fd = -1;
    }
}

void guard_close_triggers(void)
{
    for (int i = 0; i < nrules; i++) {
        stall_trigger_close(rules + i);
        rules[i].stall_tried = 0;
    }
}

/* Register the kernel trigger once. On any refusal the engine keeps the rule
 * and samples the "total=" counter every tick, logging one info line. */
static void stall_trigger_setup(guard_rule_t *r)
{
    const char *res = guard_metric_stall_resource(r->metric);
    const char *name = guard_metric_names[r->metric];
    char rel[32], cmd[64];
    unsigned long long threshold_us, window_us;
    int fd, len;
    ssize_t n;

    if (r->stall_tried || !res)
        return;
    r->stall_tried = 1;
    if (!proc_root_is_procfs()) {
        guard_log("%s: proc root is not procfs; sampling total= every tick", name);
        return;
    }
    snprintf(rel, sizeof rel, "pressure/%s", res);
    fd = openat(proc_root_fd(), rel, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        guard_log("%s: cannot open /proc/pressure/%s (%s); sampling total= every tick",
                  name, res, strerror(errno));
        return;
    }
    threshold_us = (unsigned long long)(r->threshold * 1000.0 + .5);
    window_us = (unsigned long long)(r->info.duration * 1e6 + .5);
    len = snprintf(cmd, sizeof cmd, "%s %llu %llu\n",
                   guard_metric_stall_full(r->metric) ? "full" : "some",
                   threshold_us, window_us);
    errno = 0;
    n = len > 0 ? write(fd, cmd, (size_t)len) : -1;
    if (n != len) {
        int saved = errno;

        close(fd);
        guard_log("%s: kernel refused the PSI trigger%s%s; sampling total= every tick",
                  name, saved ? ": " : "", saved ? strerror(saved) : "");
        return;
    }
    r->stall_fd = fd;
}

/* Fire or re-arm one stall rule from the "total=" delta over its window. */
static void stall_evaluate(guard_rule_t *r, int i, double now)
{
    const pressure_t *p = pressure_current(guard_metric_pressure(r->metric));
    int full = guard_metric_stall_full(r->metric);
    unsigned long long total, ref;
    double cutoff, delta_ms;

    /* Consume the POLLPRI event even if the main loop already saw it. */
    stall_trigger_drain(r);
    if (!p || !(full ? p->have_full : p->have_some)) {
        r->info.state = GUARD_IDLE;
        r->info.matched = 0;
        r->sys_pending = r->sys_false = 0;
        return;
    }
    total = full ? p->full_total : p->some_total;
    stall_hist_push(r, now, total);
    r->info.matched = 1;
    cutoff = now - r->info.duration;
    if (r->stall_n < 2 || !stall_ref(r, cutoff, &ref) || total < ref) {
        r->info.state = r->sys_fired ? GUARD_FIRED : GUARD_ARMED;
        return;
    }
    delta_ms = (double)(total - ref) / 1000.0;
    r->info.value = delta_ms;
    if (!(delta_ms > r->threshold)) {
        /* Re-arm like the other system rules: one full window (the duration)
         * of false samples before it can fire again. */
        if (!r->sys_false) { r->sys_false = 1; r->false_since = now; }
        if (now - r->false_since + 1e-9 >= r->info.duration) {
            if (r->sys_fired) {
                char text[GUARD_TEXT_MAX + 16];

                snprintf(text, sizeof text, "re-armed: %.240s", r->info.text);
                guard_json_rule("rearmed", r, NULL, 0, 0, text);
            }
            r->sys_fired = 0;
        }
        r->info.state = r->sys_fired ? GUARD_FIRED : GUARD_ARMED;
        return;
    }
    r->sys_false = 0;
    if (r->sys_fired) {
        r->info.state = GUARD_FIRED;
        return;
    }
    r->info.since = now;
    r->info.state = GUARD_ARMED;
    const proc_t *target = NULL; double largest = -1;
    if (r->largest >= 0) {
        for (size_t k = 0; k < capacity; k++) {
            sample_t *s = table + k;
            if (!s->used || s->generation != generation || !(s->members & (UINT32_C(1) << i)) || !matches(r, &s->p)) continue;
            double x = r->largest == GM_RSS ? (double)s->p.rss : s->cpu;
            if (r->largest == GM_CPU && !s->have_cpu) continue;
            if (x > largest) { largest = x; target = &s->p; }
        }
        if (!target) {
            r->info.state = GUARD_IDLE;
            return;
        }
    }
    if (action(r, target, delta_ms)) {
        r->sys_fired = 1;
        r->info.state = GUARD_FIRED;
        if (target) {
            for (size_t k = 0; k < capacity; k++) if (&table[k].p == target && !table[k].ever) {
                table[k].ever = ever_matched = 1;
                alive_count++;
            }
        }
    }
}

double guard_tick(double now)
{
    meminfo_t mem; int need_mem = 0, fullscan = 0;
    int need_net = 0, need_cgroup = 0;
    uint32_t child_mask = 0; unsigned mem_fields = 0, scan_need = 0;
    if (!nrules && !active_child()) { reap_helpers(); return 0; }
    if (!isfinite(now) || (next_tick && now + 1e-9 < next_tick)) return next_tick;
    next_tick = now + interval; generation++; reap_helpers();
    table_maybe_compact();
    memset(&mem, 0, sizeof mem);
    tick_pressure_ready = 0;
    for (int i = 0; i < nrules; i++) {
        guard_rule_t *r = rules + i;
        if (r->exec_pid && waitpid(r->exec_pid, NULL, WNOHANG) == r->exec_pid) r->exec_pid = 0;
        r->info.matched = 0; r->info.value = 0; r->info.worst_pid = 0; r->info.since = 0;
        r->info.state = r->enabled ? GUARD_IDLE : GUARD_DISABLED;
        if (!r->enabled) continue;
        if (r->selector == GS_NAME || r->selector == GS_USER ||
            r->selector == GS_CGROUP || r->largest >= 0) fullscan = 1;
        if (r->selector == GS_CHILDREN) child_mask |= UINT32_C(1) << i;
        if (r->selector == GS_CGROUP) need_cgroup = 1;
        if (r->metric == GM_NET) { need_net = 1; fullscan = 1; }
        if (r->metric == GM_MEM || r->metric == GM_MEMAVAIL || r->metric == GM_SWAP || (r->percent && r->metric == GM_RSS)) need_mem = 1;
        if (guard_metric_is_stall(r->metric)) stall_trigger_setup(r);
    }
    if (need_mem) mem_fields = memory_sample(&mem);
    if (need_cgroup) scan_need |= PROC_NEED_CGROUP;
    if (need_net) scan_need |= PROC_NEED_NET;
    for (size_t k = 0; k < capacity; k++) table[k].members &= ~child_mask;
    if (fullscan && (!next_scan || now + 1e-9 >= next_scan || need_net)) {
        int a, b, c, d;
        next_scan = now + 1;
        for (size_t k = 0; k < capacity; k++) {
            for (int i = 0; i < nrules; i++) if (rules[i].selector == GS_NAME || rules[i].selector == GS_USER ||
                rules[i].selector == GS_CGROUP || rules[i].largest >= 0)
                table[k].members &= ~(UINT32_C(1) << i);
        }
        if (!scan_procs_ex(&scan, &a, &b, &c, &d, scan_need)) {
            if (need_net) netproc_update(scan.items, scan.n, now);
            for (size_t k = 0; k < scan.n; k++) {
                proc_t *p = scan.items + k; uint32_t mask = 0;
                if (p->state == 'Z' || p->state == 'X') continue;
                for (int i = 0; i < nrules; i++) if (rules[i].enabled && matches(rules + i, p)) mask |= UINT32_C(1) << i;
                if (mask || p->pid == active_child()) {
                    sample_t *s = sample(p, now);
                    if (s) {
                        s->members |= mask;
                        if (need_net) {
                            s->net_generation = generation;
                            s->have_net = p->net_rx >= 0 && p->net_tx >= 0;
                            s->net = s->have_net ? p->net_rx + p->net_tx : 0;
                        }
                    }
                }
            }
        }
    }
    for (int i = 0; i < nrules; i++) if (rules[i].enabled) {
        if (rules[i].selector == GS_PID) {
            sample_t *s = sample_pid(rules[i].pid, now); if (s) s->members |= UINT32_C(1) << i;
        } else if (rules[i].selector == GS_CHILDREN) {
            uint32_t mask = 0; int first = i;
            for (int j = 0; j < nrules; j++) if (rules[j].enabled && rules[j].selector == GS_CHILDREN && rules[j].pid == rules[i].pid) {
                mask |= UINT32_C(1) << j; if (j < first) first = j;
            }
            if (first == i) descendants(rules[i].pid, mask, now);
        }
    }
    if (active_child()) sample_pid(active_child(), now);
    /* Re-sample known members between discovery passes. No insertion here:
     * a recycled PID is picked up by its selector on the next discovery. */
    for (size_t k = 0; k < capacity; k++) {
        sample_t *s = table + k; proc_t p;
        if (s->used && s->generation != generation && (s->members || s->ever) && !s->gone) {
            errno = 0;
            int rc = read_one_proc_ex(s->p.pid, &p, 0);
            if (!rc && p.starttime == s->p.starttime && p.state != 'Z' && p.state != 'X') {
                /* Update in place: table growth would invalidate this iteration. */
                unsigned long long ticks = p.utime + p.stime;
                s->have_cpu = now > s->at && ticks >= s->ticks;
                s->cpu = s->have_cpu ? 100.0 * (double)(ticks - s->ticks) / sysconst()->hz / (now - s->at) : 0;
                s->uncertain = 0; s->p = p; s->p.pcpu = s->cpu; s->at = now; s->ticks = ticks; s->generation = generation;
                if (p.pid == active_child()) guard_child_sample(&s->p);
            } else {
                /* Missing/replaced/zombie means gone; permission or parse
                 * failure means unknown, so headless must wait for TTL. */
                s->gone = !rc || errno == ENOENT || errno == ESRCH;
                s->uncertain = !s->gone;
            }
        }
    }
    alive_count = 0;
    for (size_t k = 0; k < capacity; k++) {
        sample_t *s = table + k;
        if (!s->used) continue;
        int alive = s->generation == generation;
        if ((alive || s->uncertain) && s->ever) alive_count++;
        for (int i = 0; i < nrules; i++) {
            guard_rule_t *r = rules + i; evaluation_t *e = s->eval + i;
            if (!r->enabled) continue;
            /* Escalation survives a name/UID change and remains identity-bound. */
            if (e->kill_pending && now + 1e-9 >= e->escalation) {
                if (alive && !protected(&s->p)) {
                    if (dry_run || e->simulated) {
                        guard_log_event("would_fire", "kill", r, &s->p, 0, 0, r->info.unit,
                                        "would kill %d (%s) after term", s->p.pid, s->p.comm);
                    } else if (!send_checked(&s->p, SIGKILL)) {
                        guard_log_event("fired", "kill", r, &s->p, 0, 0, r->info.unit,
                                        "kill %d (%s) after term", s->p.pid, s->p.comm);
                    } else {
                        guard_log_event("error", "kill", r, &s->p, 0, 0, r->info.unit,
                                        "kill %d after term failed: %s", s->p.pid, strerror(errno));
                    }
                }
                e->kill_pending = 0;
            }
            if (!alive || !(s->members & (UINT32_C(1) << i)) ||
                (r->selector != GS_CHILDREN && !matches(r, &s->p))) { e->pending = 0; continue; }
            if (r->selector == GS_SYSTEM) continue;
            if (!s->ever) { s->ever = ever_matched = 1; alive_count++; }
            r->info.matched++;
            double v = NAN, threshold = r->threshold;
            switch (r->metric) {
            case GM_CPU: if (s->have_cpu) v = s->cpu; break;
            case GM_RSS: v = (double)s->p.rss; break;
            case GM_MEM: if (mem.total) v = (double)s->p.rss / ((double)mem.total * 1024) * 100; break;
            case GM_THREADS: v = s->p.nthreads; break;
            case GM_FDS:
                if (s->fd_generation != generation) { s->fds = proc_count_fds(s->p.pid); s->fd_generation = generation; }
                if (s->fds >= 0) v = s->fds;
                break;
            case GM_IO: if (io_value(s, now)) v = s->io; break;
            case GM_NET: if (s->have_net && s->net_generation == generation) v = s->net; break;
            }
            if (r->percent && r->metric == GM_RSS) threshold = mem.total ? threshold * (double)mem.total * 1024 / 100 : NAN;
            if (isfinite(v) && (!r->info.worst_pid || (r->op == GO_LT || r->op == GO_LE ? v < r->info.value : v > r->info.value))) {
                r->info.value = v; r->info.worst_pid = s->p.pid;
            }
            if (r->info.state == GUARD_IDLE) r->info.state = r->info.fired ? GUARD_FIRED : GUARD_ARMED;
            evaluate(r, e, &s->p, v, threshold, now);
        }
    }
    for (int i = 0; i < nrules; i++) {
        guard_rule_t *r = rules + i; double v = NAN, threshold = r->threshold;
        if (!r->enabled || r->selector != GS_SYSTEM) continue;
        if (guard_metric_is_stall(r->metric)) { stall_evaluate(r, i, now); continue; }
        if (r->metric == GM_MEMAVAIL && (mem_fields & HAVE_AVAIL)) v = (double)mem.avail * 1024;
        if (r->metric == GM_SWAP && (mem_fields & (HAVE_SWAP_TOTAL | HAVE_SWAP_FREE)) == (HAVE_SWAP_TOTAL | HAVE_SWAP_FREE) && mem.swap_free <= mem.swap_total) v = (double)(mem.swap_total - mem.swap_free) * 1024;
        if (r->metric == GM_PSI || r->metric == GM_PSI_MEM || r->metric == GM_PSI_CPU || r->metric == GM_PSI_IO) {
            const pressure_t *p = pressure_current(guard_metric_pressure(r->metric));

            if (p && p->have_some && isfinite(p->some10) && p->some10 >= 0)
                v = p->some10;
        }
        if (r->percent) {
            double total = r->metric == GM_SWAP ? mem.swap_total : mem.total;
            threshold = total > 0 ? threshold * total * 1024 / 100 : NAN;
        }
        if (!isfinite(v) || !isfinite(threshold)) { r->sys_pending = r->sys_false = 0; continue; }
        r->info.value = v; r->info.matched = 1;
        r->info.state = r->sys_fired ? GUARD_FIRED : GUARD_ARMED;
        if (!compare(v, threshold, r->op)) {
            r->sys_pending = 0;
            if (!r->sys_false) { r->sys_false = 1; r->false_since = now; }
            if (now - r->false_since + 1e-9 >= r->info.duration) {
                if (r->sys_fired) {
                    char text[GUARD_TEXT_MAX + 16];

                    snprintf(text, sizeof text, "re-armed: %.240s", r->info.text);
                    guard_json_rule("rearmed", r, NULL, 0, 0, text);
                }
                r->sys_fired = 0;
            }
            r->info.state = r->sys_fired ? GUARD_FIRED : GUARD_ARMED;
            continue;
        }
        r->sys_false = 0;
        if (r->sys_fired) continue;
        if (!r->sys_pending) {
            char text[GUARD_TEXT_MAX + 16];

            r->sys_pending = 1; r->sys_since = now;
            snprintf(text, sizeof text, "pending: %.240s", r->info.text);
            guard_json_rule("pending", r, NULL, 1, v, text);
        }
        r->info.since = r->sys_since; r->info.state = GUARD_PENDING;
        if (now - r->sys_since + 1e-9 < r->info.duration) continue;
        const proc_t *target = NULL; double largest = -1;
        if (r->largest >= 0) {
            for (size_t k = 0; k < capacity; k++) {
                sample_t *s = table + k;
                if (!s->used || s->generation != generation || !(s->members & (UINT32_C(1) << i)) || !matches(r, &s->p)) continue;
                double x = r->largest == GM_RSS ? (double)s->p.rss : s->cpu;
                if (r->largest == GM_CPU && !s->have_cpu) continue;
                if (x > largest) { largest = x; target = &s->p; }
            }
            if (!target) { r->info.state = GUARD_IDLE; continue; }
        }
        if (action(r, target, v)) {
            r->sys_fired = 1; r->sys_pending = 0; r->info.state = GUARD_FIRED;
            if (target) {
                for (size_t k = 0; k < capacity; k++) if (&table[k].p == target && !table[k].ever) {
                    table[k].ever = ever_matched = 1; alive_count++;
                }
            }
        }
    }
    return nrules || active_child() ? next_tick : 0;
}

int guard_poll_fds(int *fds, int max)
{
    int n = 0;

    if (!fds || max <= 0)
        return 0;
    for (int i = 0; i < nrules && n < max; i++)
        if (rules[i].enabled && rules[i].stall_fd >= 0)
            fds[n++] = rules[i].stall_fd;
    return n;
}

void guard_kick(void)
{
    /* A PSI trigger descriptor is ready: run the next tick at once. The
     * stall decisions use the sampled total= counters, so a kick only
     * shortens the latency; it can never fire before the window is seen. */
    next_tick = 0;
}
