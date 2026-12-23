/* Private guard implementation; the public contract lives in guard.h. */
#ifndef MTOP_GUARD_INTERNAL_H
#define MTOP_GUARD_INTERNAL_H
#include "guard.h"
#include "proc.h"

enum { GS_PID, GS_NAME, GS_USER, GS_CHILDREN, GS_CGROUP, GS_SYSTEM };
enum { GM_CPU, GM_RSS, GM_MEM, GM_THREADS, GM_FDS, GM_IO, GM_NET,
       GM_MEMAVAIL, GM_SWAP, GM_PSI, GM_PSI_CPU, GM_PSI_MEM, GM_PSI_IO,
       GM_STALL_CPU, GM_STALL_MEM, GM_STALL_IO, GM_STALL_MEM_FULL,
       GM_STALL_IO_FULL };
#define GM_METRIC_COUNT (GM_STALL_IO_FULL + 1)
enum { GO_GT, GO_LT, GO_GE, GO_LE };
enum { GA_NOTIFY, GA_STOP, GA_CONT, GA_TERM, GA_KILL, GA_EXEC, GA_SNAPSHOT };

/* Samples kept per stall rule for the "total=" fallback window. 10 s at the
 * minimum interval (0.05 s) needs 200; the extra covers kicked ticks. */
#define GUARD_STALL_SAMPLES 512
typedef struct {
    double at;
    unsigned long long total;
} guard_stall_sample_t;

typedef struct {
    guard_info_t info;
    int selector, pid, metric, op, percent, action, largest, target_user;
    uid_t uid, target_uid;
    double threshold, escalate;
    char name[GUARD_TEXT_MAX], command[GUARD_TEXT_MAX];
    int has_escalation, enabled, sys_fired, sys_pending, sys_false;
    double false_since, sys_since;
    pid_t exec_pid;
    /* 1.1 stall triggers: kernel PSI trigger fd (-1 none) and the
     * "total=" history used when the kernel refuses it (or off procfs). */
    int stall_fd, stall_tried;
    guard_stall_sample_t *stall_hist;
    unsigned stall_n, stall_head;
} guard_rule_t;

extern const char *const guard_metric_names[GM_METRIC_COUNT];
int guard_metric_is_stall(int metric);
int guard_metric_stall_full(int metric);
const char *guard_metric_stall_resource(int metric);
int guard_metric_pressure(int metric);  /* 0 cpu, 1 memory, 2 io, -1 none */

int guard_parse(const char *text, guard_rule_t *r, char *err, size_t n);
void guard_log(const char *fmt, ...);
/* Child-side cleanup: drop inherited kernel trigger descriptors. */
void guard_close_triggers(void);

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
