/*
 * guard.c - the rule guard. Phase 4 contract stub: rules are stored as text
 * and never evaluated; nothing is ever signalled. The data side replaces it.
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "guard.h"

static char rules[GUARD_RULES_MAX][GUARD_TEXT_MAX];
static int enabled[GUARD_RULES_MAX];
static int nrules, dry_run;
static double interval = GUARD_INTERVAL_DEFAULT;

void guard_init(void) {}
void guard_free(void) { nrules = 0; }

int guard_check(const char *text, char *err, size_t errcap)
{
    if (!text || !*text) {
        snprintf(err, errcap, "empty rule");
        return -1;
    }
    return 0;
}

int guard_add(const char *text, char *err, size_t errcap)
{
    if (guard_check(text, err, errcap) != 0)
        return -1;
    if (nrules >= GUARD_RULES_MAX) {
        snprintf(err, errcap, "at most %d rules", GUARD_RULES_MAX);
        return -1;
    }
    snprintf(rules[nrules], GUARD_TEXT_MAX, "%s", text);
    enabled[nrules] = 1;
    return nrules++;
}

int guard_remove(int i)
{
    if (i < 0 || i >= nrules)
        return -1;
    memmove(rules[i], rules[i + 1], (size_t)(nrules - i - 1) * GUARD_TEXT_MAX);
    memmove(&enabled[i], &enabled[i + 1], (size_t)(nrules - i - 1) * sizeof enabled[0]);
    nrules--;
    return 0;
}

void guard_clear(void) { nrules = 0; }
int guard_count(void) { return nrules; }

int guard_info(int i, guard_info_t *out)
{
    if (i < 0 || i >= nrules)
        return -1;
    memset(out, 0, sizeof *out);
    snprintf(out->text, sizeof out->text, "%s", rules[i]);
    out->state = enabled[i] ? GUARD_IDLE : GUARD_DISABLED;
    return 0;
}

void guard_set_enabled(int i, int on) { if (i >= 0 && i < nrules) enabled[i] = on; }
void guard_set_dry_run(int on) { dry_run = on; }
int guard_dry_run(void) { return dry_run; }
void guard_set_interval(double s) { if (s >= 0.05 && s <= 60) interval = s; }
double guard_interval(void) { return interval; }

double guard_tick(double now) { return nrules ? now + interval : 0.0; }

int guard_log_count(void) { return 0; }
const char *guard_log_line(int i) { (void)i; return ""; }
int guard_take_event(char *buf, size_t n) { (void)buf; (void)n; return 0; }
void guard_set_kill_fn(guard_kill_fn fn) { (void)fn; }

int guard_spawn(char *const argv[], char *err, size_t errcap)
{
    (void)argv;
    snprintf(err, errcap, "launching a command is not implemented yet");
    return -1;
}
int guard_child_pid(void) { return 0; }
const char *guard_child_log(void) { return ""; }
int guard_child_reaped(char *buf, size_t n) { (void)buf; (void)n; return 0; }
int guard_child_status(void) { return -1; }

int guard_run_headless(double ttl)
{
    (void)ttl;
    fprintf(stderr, "mtop: --guard is not implemented yet\n");
    return 1;
}

int guard_detach(double ttl, char *err, size_t errcap)
{
    (void)ttl;
    snprintf(err, errcap, "detaching is not implemented yet");
    return -1;
}

const char *guard_state_dir(void) { return ""; }
int guard_remote_list(guard_remote_t *out, int max) { (void)out; (void)max; return 0; }

int guard_remote_stop(int pid, char *err, size_t errcap)
{
    (void)pid;
    snprintf(err, errcap, "not implemented yet");
    return -1;
}

int guard_remote_attach(int pid, char *err, size_t errcap)
{
    return guard_remote_stop(pid, err, errcap);
}
