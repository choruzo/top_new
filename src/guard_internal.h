/* Private guard implementation; the public contract lives in guard.h. */
#ifndef MTOP_GUARD_INTERNAL_H
#define MTOP_GUARD_INTERNAL_H
#include "guard.h"
#include "proc.h"

enum { GS_PID, GS_NAME, GS_USER, GS_CHILDREN, GS_SYSTEM };
enum { GM_CPU, GM_RSS, GM_MEM, GM_THREADS, GM_FDS, GM_IO,
       GM_MEMAVAIL, GM_SWAP, GM_PSI };
enum { GO_GT, GO_LT, GO_GE, GO_LE };
enum { GA_NOTIFY, GA_STOP, GA_CONT, GA_TERM, GA_KILL, GA_EXEC };
typedef struct {
    guard_info_t info;
    int selector, pid, metric, op, percent, action, largest, target_user;
    uid_t uid, target_uid;
    double threshold, escalate;
    char name[GUARD_TEXT_MAX], command[GUARD_TEXT_MAX];
    int has_escalation, enabled, sys_fired, sys_pending, sys_false;
    double false_since, sys_since;
    pid_t exec_pid;
} guard_rule_t;
int guard_parse(const char *text, guard_rule_t *r, char *err, size_t n);
void guard_log(const char *fmt, ...);

/* JSON log internals shared with guard_bg.c (phase 7). */
void guard_json_event(const char *event, const char *rule, const char *action,
                      int have_pid, int pid, const char *comm,
                      int have_value, double value, const char *unit,
                      const char *message);
void guard_json_plain(const char *event, const char *message);
int guard_json_active(void);
int guard_alive(void);
void guard_protect(int pid);
int guard_pid_protected(int pid);
void guard_after_fork(void);
void guard_child_sample(const proc_t *p);
void guard_bg_reset(void);

/* Test hooks for the per-identity sample table (see test_guard.c). */
size_t guard_table_capacity(void);
size_t guard_table_used(void);
#endif
