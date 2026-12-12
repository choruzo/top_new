/*
 * guard.h - the rule guard (phase 4): "if a process uses more than X for
 * Y seconds, do Z". Meant for short tests, not as a permanent service.
 *
 * Rule text (one line, also the mtoprc "rule = ..." value and --rule):
 *
 *   <selector> <metric> <op> <threshold> [for <duration>] -> <action>
 *
 *   selector   pid:N | name:STR | user:NAME|UID | children-of:N | system
 *              (name: is a case-insensitive substring of comm, or an anchored
 *              match when it starts with '^' and/or ends with '$')
 *   metric     per process: cpu (100% = one core), rss, mem (% of RAM),
 *              threads, fds, io (read+write bytes/s)
 *              system only: memavail, swap (used), psi (memory some avg10)
 *   op         > | < | >= | <=
 *   threshold  number with optional unit: % (cpu, mem; for rss/memavail/swap
 *              a % of RAM / of swap), K M G T (bytes, powers of 1024),
 *              /s suffix allowed on io
 *   duration   Ns, Nms, Nm (default 0s: fire at the first sample over)
 *   action     notify | stop | cont | term | kill | term, kill after Ns
 *              | exec "command"      (run through /bin/sh -c, with MTOP_PID,
 *                                     MTOP_RULE and MTOP_VALUE in the env)
 *              With the system selector an action other than notify/exec
 *              needs a target: "kill largest rss [of user:NAME]" /
 *              "term largest cpu ...".
 *
 * Semantics:
 *   - The condition must hold on every sample for the whole duration
 *     (hysteresis); one sample under resets it.
 *   - A rule fires at most once per (pid, starttime); system rules re-arm
 *     after the condition has been false for one full duration.
 *   - Safeguards, never overridable: PID 1, mtop itself and its ancestors,
 *     kernel threads. starttime is checked right before every signal.
 *   - Dry run: everything is evaluated and logged ("would term ..."), no
 *     signal is sent and nothing is executed.
 *
 * Time is passed in (mono() seconds) so tests can drive it. No allocation
 * per tick in steady state.
 */
#ifndef MTOP_GUARD_H
#define MTOP_GUARD_H

#include <stddef.h>
#include <stdio.h>
#include <sys/types.h>

#define GUARD_RULES_MAX 32
#define GUARD_TEXT_MAX  256     /* rule text, NUL included        */
#define GUARD_LOG_MAX   200     /* log lines kept (ring)          */
#define GUARD_LINE_MAX  160     /* one log line, NUL included     */
#define GUARD_INTERVAL_DEFAULT 0.25
#define GUARD_TTL_DEFAULT      3600.0

/* Rule state for the UI. */
enum {
    GUARD_ARMED,                /* watching, condition false          */
    GUARD_PENDING,              /* condition true since `since`       */
    GUARD_FIRED,                /* acted at least once                */
    GUARD_DISABLED,             /* switched off by the user           */
    GUARD_IDLE                  /* no process matches the selector    */
};

typedef struct {
    char text[GUARD_TEXT_MAX];  /* normalised rule text               */
    int state;                  /* GUARD_*                            */
    double since;               /* mono() when PENDING started        */
    double duration;            /* seconds the condition must hold    */
    int matched;                /* processes the selector matches now */
    int fired;                  /* times the action ran               */
    double value;               /* worst current value, metric units  */
    int worst_pid;              /* process with that value, 0 = system*/
    char unit[8];               /* "%", "B", "B/s", "" ...            */
} guard_info_t;

/* Call once; records mtop's own pid and ancestors as protected. */
void guard_init(void);
void guard_free(void);

/*
 * Parse and add a rule. Returns its index, or -1 with an English message
 * in err ("expected '->' after the duration", with the column when useful).
 * guard_check() only parses.
 */
int guard_add(const char *text, char *err, size_t errcap);
int guard_check(const char *text, char *err, size_t errcap);
int guard_remove(int i);
void guard_clear(void);
int guard_count(void);
int guard_info(int i, guard_info_t *out);
void guard_set_enabled(int i, int on);

void guard_set_dry_run(int on);
int guard_dry_run(void);

/* Sampling interval, seconds (0.05 .. 60). */
void guard_set_interval(double secs);
double guard_interval(void);

/*
 * Sample the affected processes and the system metrics the rules need,
 * evaluate, act. Only reads /proc when a tick is due. Returns the time
 * (mono seconds) of the next tick it wants, or 0 when there are no rules.
 */
double guard_tick(double now);

/* Log ring, i = 0 the oldest. Lines start with "HH:MM:SS ". */
int guard_log_count(void);
const char *guard_log_line(int i);

/* New log lines since the last call, one at a time, for the status line.
 * Returns 1 if buf was filled. */
int guard_take_event(char *buf, size_t n);

/*
 * Phase 7: also write every log event as one JSON object per line to f
 * (NULL stops): {"time":<epoch s>,"rule":"<text>","event":"pending"|
 * "fired"|"would_fire"|"rearmed"|"error"|"child_exit"|"info",
 * "action":"term"|..|null,"pid":N|null,"comm":".."|null,
 * "value":<number>|null,"unit":"..","message":"<the text log line>"}.
 * Flushed after each line. The detached guard writes the same lines to
 * "<state file>.jsonl" next to its state file when it was started with a
 * JSON log.
 */
void guard_set_json_log(FILE *f);

/* Test hook: replace kill() (after the starttime check). NULL restores. */
typedef int (*guard_kill_fn)(int pid, unsigned long long starttime, int sig);
void guard_set_kill_fn(guard_kill_fn fn);

/* ---- launched test: mtop --rule ... -- ./cmd args ---------------------- */

/*
 * fork + exec argv as a child of mtop (its own process group, same
 * terminal stdin/stdout are NOT shared: stdin from /dev/null, stdout and
 * stderr to the file guard_child_log() names, so the UI is not garbled).
 * Returns the pid or -1 with a message in err.
 */
int guard_spawn(char *const argv[], char *err, size_t errcap);
int guard_child_pid(void);          /* 0 when none                      */
const char *guard_child_log(void);  /* path of its output, "" if none  */

/*
 * Reap the child if it exited (non-blocking). Returns 1 once when it has
 * just exited, with a one-line summary in buf: "./cmd exited with status 0
 * after 12.3s; peak rss 512M, peak cpu 98%; rules fired: 1".
 */
int guard_child_reaped(char *buf, size_t n);
int guard_child_status(void);       /* exit code (128+sig if killed), -1 */

/*
 * Headless mode (--guard): run the rules without a UI, logging to stderr,
 * until the launched child exits (exit code = the child's), every matched
 * process is gone, the ttl runs out, or SIGINT/SIGTERM. Returns the exit
 * code for main().
 */
int guard_run_headless(double ttl);

/* ---- detached guard (D in the guard panel) ----------------------------- */

/*
 * Leave the current rules running in a background process (fork + setsid,
 * no terminal) for at most ttl seconds. It ends on its own when every
 * process its rules matched is gone or the ttl expires. It writes a state
 * file in guard_state_dir() with its pid, rules, ttl and log. On success
 * the rules are removed from this mtop and the background pid is returned;
 * -1 with a message otherwise.
 */
int guard_detach(double ttl, char *err, size_t errcap);

/* $XDG_RUNTIME_DIR/mtop, else /tmp/mtop-$UID (created 0700). */
const char *guard_state_dir(void);

/* Detached guards found in the state dir. A state file is removed only when
 * its identity is provably gone; entries that cannot be verified are hidden
 * but kept (the binary may have been renamed or the root not be procfs). */
typedef struct {
    int pid;
    double started;             /* wall-clock seconds since the epoch */
    double ttl;
    int nrules;
    char rules[GUARD_RULES_MAX][GUARD_TEXT_MAX];
    char last_log[GUARD_LINE_MAX];
} guard_remote_t;

/* Fill up to max entries; returns how many. */
int guard_remote_list(guard_remote_t *out, int max);

/* Stop a detached guard (SIGTERM to it, checked against its state file).
 * Returns 0 or -1 with a message. */
int guard_remote_stop(int pid, char *err, size_t errcap);

/* Stop it and add its rules to this mtop ("re-attach"). */
int guard_remote_attach(int pid, char *err, size_t errcap);

#endif /* MTOP_GUARD_H */
