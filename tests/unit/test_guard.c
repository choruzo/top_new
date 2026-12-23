/* Guard rules are evaluated against a private, mutable fixture root.
 * Only the recording hook receives signals; no fixture PID is real authority. */
#define _GNU_SOURCE
#include "guard.h"
#include "guard_internal.h"
#include "util.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int checks, failures, hits, lastpid, lastsig;
static char root[4096];
static void check(int yes, const char *name)
{
    checks++;
    if (!yes) { fprintf(stderr, "FAIL %s\n", name); failures++; }
}
static int record(int pid, unsigned long long start, int sig)
{
    (void)start; hits++; lastpid = pid; lastsig = sig; return 0;
}
static int refuse(int pid, unsigned long long start, int sig)
{
    (void)pid; (void)start; (void)sig; errno = EPERM; return -1;
}
static size_t read_stream(FILE *f, char *buf, size_t cap)
{
    size_t n;

    fflush(f);
    rewind(f);
    n = fread(buf, 1, cap - 1, f);
    buf[n] = '\0';
    return n;
}
static void write_file(const char *rel, const char *text)
{
    char path[8192]; snprintf(path, sizeof path, "%s/%s", root, rel);
    FILE *f = fopen(path, "w"); assert(f); assert(fputs(text, f) >= 0); assert(!fclose(f));
}
static void process(int pid, int parent, const char *comm, unsigned flags,
                    unsigned long long start, unsigned long long ticks, unsigned pages)
{
    char path[8192], rel[64], text[2048];
    snprintf(path, sizeof path, "%s/%d", root, pid); assert(!mkdir(path, 0700) || errno == EEXIST);
    snprintf(rel, sizeof rel, "%d/stat", pid);
    snprintf(text, sizeof text, "%d (%s) S %d 0 0 0 0 %u 0 0 0 0 %llu 0 0 0 20 0 2 0 %llu 10000000 %u 0 0\n", pid, comm, parent, flags, ticks, start, pages);
    write_file(rel, text);
    snprintf(rel, sizeof rel, "%d/status", pid); write_file(rel, "Uid: 1234 1234 1234 1234\n");
}
static int recycle_after_signal(int pid, unsigned long long start, int sig)
{
    record(pid, start, sig);
    process(pid, 100, "replacement", 0, start + 1, 10, 512);
    return 0;
}
static void reset(void)
{
    guard_free(); guard_init(); guard_set_kill_fn(record); hits = lastpid = lastsig = 0;
    process(101, 100, "Stress-worker", 0, 1010, 10, 512);
    write_file("meminfo", "MemTotal: 1048576 kB\nMemAvailable: 524288 kB\nSwapTotal: 262144 kB\nSwapFree: 131072 kB\n");
}
static int add(const char *text)
{
    char err[256]; int i = guard_add(text, err, sizeof err);
    if (i < 0) fprintf(stderr, "add failed: %s: %s\n", text, err);
    check(i >= 0, "add valid rule"); return i;
}
static guard_info_t info(int i) { guard_info_t r; memset(&r, 0, sizeof r); check(!guard_info(i, &r), "get info"); return r; }
static void parser_tests(void)
{
    static const char *valid[] = {
        "pid:100 rss > 1G for 5s -> snapshot", "system psi.mem > 20 for 10s -> snapshot",
        "pid:100 cpu > 50% -> notify", "pid:100 cpu>=0 for 500ms -> term",
        "pid:100 rss > 1K -> stop", "pid:100 rss > 1M -> cont", "pid:100 rss >= 1G -> kill",
        "pid:100 rss < 1T -> notify", "pid:100 rss > 25% -> notify", "pid:100 mem <= 2% for 1m -> notify",
        "pid:100 threads > 3 -> notify", "pid:100 fds < 10 -> notify", "pid:100 io > 1M/s -> notify",
        "name:stress rss > 1G for 5s -> term, kill after 2s", "name:^Stress$ cpu > 10% -> notify",
        "user:0 rss > 1G -> notify", "children-of:100 cpu > 0% -> notify", "system memavail < 10% -> notify",
        "system swap > 50% -> notify", "system psi > 10 -> notify", "system memavail < 1G -> kill largest rss",
        "system swap > 1M -> term largest cpu of user:0", "system psi >= 0 -> stop largest rss",
        "pid:100 threads > 0 -> exec \"echo $MTOP_PID\"", "system psi > 0 -> exec \"echo \\\"hello\\\"\"",
        "   pid:100   rss > 1024 for 0s -> notify  ", "pid:100 io >= 10/s -> notify",
        "pid:100 cpu >= .5% for 1.5s -> notify", "pid:100 io > 1T/s for 0ms -> notify",
        "system swap > 1K -> stop largest cpu of user:1234", "name:stress$ rss < 1 -> notify",
        "name:^stress rss > 0 -> notify", "name:foo>bar rss > 0 -> notify", "user:1234 fds > 0 -> notify", "system memavail > 0 -> exec \"true\"",
        "cgroup:/test.slice rss > 1G -> term", "cgroup:test.slice rss > 0 -> notify",
        "pid:100 net > 1M/s -> notify", "name:stress net > 100K -> notify", "pid:100 net >= 0 -> stop",
        "system psi.cpu > 10 -> notify", "system psi.mem >= 0 -> notify", "system psi.io > 5 -> exec \"true\"",
        "system stall.cpu > 150ms -> notify", "system stall.mem > 150ms in 2s -> kill largest rss",
        "system stall.io.full > 100us in 500ms -> notify", "system stall.io > 0ms in 1.5s -> notify",
        "system stall.mem.full > 1ms in 10s -> stop largest cpu of user:1234"
    };
    static const char *invalid[] = {
        "", "  ", "garbage", "pid:0 cpu > 0 -> term", "pid:-1 cpu > 0 -> term", "pid:999999999999 cpu > 0 -> term",
        "pid:x cpu > 0 -> term", "name: cpu > 0 -> term", "name:^$ cpu > 0 -> term", "user:___mtop_no_user___ rss > 0 -> term",
        "cgroup: rss > 1G -> term", "system cpu > 1 -> notify", "pid:100 psi > 0 -> notify",
        "system net > 1 -> notify", "pid:100 net > 1% -> notify", "pid:100 psi.cpu > 1 -> notify",
        "system psi.cpu > 1% -> notify", "system stall.cpu < 150ms -> notify",
        "system stall.cpu >= 150ms -> notify", "system stall.cpu > 150 -> notify",
        "system stall.cpu > 150s -> notify", "system stall.cpu > 150ms in 100ms -> notify",
        "system stall.cpu > 150ms in 11s -> notify", "system stall.cpu > 150ms in 1m -> notify",
        "system stall.cpu > 150ms for 1s -> notify", "system stall.cpu > 150ms in 1s for 2s -> notify",
        "pid:100 stall.cpu > 150ms -> notify", "system stall.cpu.full > 1ms -> notify",
        "pid:100 unknown > 0 -> term", "pid:100 rss == 1G -> term", "pid:100 rss != 1G -> term",
        "pid:100 rss > -1 -> term", "pid:100 rss > nan -> term", "pid:100 rss > 1e999 -> term",
        "pid:100 rss > 1GB -> term", "pid:100 cpu > 1M -> term", "pid:100 fds > 1% -> term",
        "pid:100 rss > 1/s -> term", "pid:100 rss > 1 for 3 -> term", "pid:100 rss > 1 for -3s -> term",
        "pid:100 rss > 1 term", "pid:100 rss > 1 -> zap", "system psi > 0 -> kill",
        "system psi > 0 -> cont largest rss", "system psi > 0 -> term largest mem",
        "system psi > 0 -> kill largest rss of pid:3", "pid:100 rss > 1 -> term, kill after -1s",
        "pid:100 rss > 1 -> exec true", "pid:100 rss > 1 -> exec \"\"", "pid:100 rss > 1 -> exec \"oops",
        "pid:100 rss > 1 -> notify garbage", "system psi > 1% -> notify", "pid:100 rss > 1 -> notify\n",
        "pid:100 rss > 1 -> snapshot now", "system psi > 1 -> snapshot largest rss"
    };
    char err[256]; guard_rule_t r;
    check(guard_check(NULL, err, sizeof err) < 0 && strstr(err, "column 1:"), "NULL rule rejected");
    for (size_t i = 0; i < sizeof valid / sizeof *valid; i++) {
        int rc = guard_parse(valid[i], &r, err, sizeof err);
        if (rc) fprintf(stderr, "valid parser case %zu: %s\n", i, err);
        check(rc == 0, "parser accepts");
        if (!rc) {
            char canonical[256]; strcpy(canonical, r.info.text);
            check(!guard_parse(canonical, &r, err, sizeof err) && !strcmp(r.info.text, canonical), "normalisation is stable");
        }
    }
    for (size_t i = 0; i < sizeof invalid / sizeof *invalid; i++) {
        int rc = guard_check(invalid[i], err, sizeof err);
        if (!rc) fprintf(stderr, "invalid parser case %zu accepted: %s\n", i, invalid[i]);
        check(rc < 0 && !strncmp(err, "column ", 7), "parser rejects with column");
    }
    check(guard_check("pid:100 rss = 1 -> notify", err, sizeof err) < 0 && strstr(err, "column 13:"), "exact error column");
    check(!guard_parse("pid:100 io > 1.5M/s for 250ms -> notify", &r, err, sizeof err) && r.threshold == 1572864 && r.info.duration == .25, "binary units and ms");
    check(!guard_parse("pid:100 rss > 1T for 2m -> notify", &r, err, sizeof err) && r.threshold == 1099511627776.0 && r.info.duration == 120, "T and minutes");
    check(!guard_parse("system stall.mem > 150ms in 2s -> notify", &r, err, sizeof err) &&
          r.threshold == 150 && r.info.duration == 2 && !strcmp(r.info.unit, "ms"), "stall ms threshold and window");
    check(!guard_parse("system stall.io > 100us in 500ms -> notify", &r, err, sizeof err) &&
          r.threshold == .1 && r.info.duration == .5, "stall us threshold converted to ms");
    check(!guard_parse("system stall.cpu > 150ms -> notify", &r, err, sizeof err) &&
          !strcmp(r.info.text, "system stall.cpu > 150ms in 1s -> notify"), "stall default window is 1s");
}
static void engine_tests(void)
{
    reset(); int i = add("pid:101 rss > 1M for 1s -> term");
    guard_tick(0); check(info(i).state == GUARD_PENDING && !hits, "pending from time zero");
    guard_tick(.9); check(!hits, "duration not yet elapsed");
    guard_tick(1); check(!hits, "not due means no work");
    guard_tick(1.2); check(hits == 1 && lastpid == 101 && lastsig == SIGTERM, "duration triggers term");
    guard_tick(2); check(hits == 1 && info(i).fired == 1, "fire once");
    process(101, 100, "Stress-worker", 0, 2020, 10, 512);
    guard_tick(3); guard_tick(4); check(hits == 2, "new starttime is independent");

    reset(); add("pid:101 rss > 1M for 1s -> term");
    guard_tick(0); process(101, 100, "Stress-worker", 0, 1010, 10, 1);
    guard_tick(.5); process(101, 100, "Stress-worker", 0, 1010, 10, 512);
    guard_tick(1); guard_tick(1.5); check(!hits, "false resets duration");
    guard_tick(2); check(hits == 1, "full true duration after reset");

    reset(); add("pid:101 rss > 1M -> term"); guard_set_dry_run(1);
    guard_tick(0); guard_tick(1);
    check(!hits && info(0).fired == 1 && strstr(guard_log_line(0), "would term 101"), "dry run logs only once");
    char ev[160]; check(guard_take_event(ev, sizeof ev) && ev[2] == ':' && ev[5] == ':', "timestamped event");
    check(!guard_take_event(ev, sizeof ev), "event drains once");

    reset(); add("pid:101 rss > 1M -> term, kill after 1s");
    guard_tick(0); guard_tick(.5); check(hits == 1, "escalation waits");
    guard_tick(1); check(hits == 2 && lastsig == SIGKILL, "escalation kills same identity");
    reset(); add("pid:101 rss > 1M -> term, kill after 1s");
    guard_tick(0); process(101, 100, "Stress-worker", 0, 2020, 10, 0);
    guard_tick(1); check(hits == 1, "escalation cannot kill recycled pid");

    reset(); process(101, 100, "Stress-worker", 0, 1010, 10, 0);
    add("pid:101 cpu >= 50% -> term"); guard_tick(0); check(!hits, "CPU needs own previous sample");
    process(101, 100, "Stress-worker", 0, 1010, 10 + (unsigned long long)sysconst()->hz, 0);
    guard_tick(1); check(hits == 1 && info(0).value == 100, "CPU uses guard elapsed time");

    reset(); add("pid:101 io > 1K/s -> notify"); guard_tick(0);
    write_file("101/io", "read_bytes: 4000\nwrite_bytes: 2000\n"); guard_tick(1);
    check(info(0).fired == 1 && info(0).value == 3000, "I/O own byte rate");
    reset(); add("pid:101 io >= 0/s -> term"); write_file("101/io", "unreadable counters\n");
    guard_tick(0); guard_tick(1); check(!hits, "missing I/O never authorizes action");
    write_file("101/io", "read_bytes: 1\nwrite_bytes: 1\n"); guard_tick(2); check(!hits, "I/O recovery needs baseline");
    guard_tick(3); check(hits == 1, "I/O recovers");

    reset(); add("name:^stress-worker$ rss > 1M -> term"); guard_tick(0);
    check(hits == 1 && info(0).matched == 1, "name anchors and case");
    process(101, 100, "prefix-stress-worker", 0, 2020, 10, 512); guard_tick(.5);
    check(info(0).matched == 0, "known name membership rechecked");
    reset(); add("children-of:100 rss > 1M -> term"); guard_tick(0);
    check(hits == 1 && lastpid == 101 && info(0).matched == 2, "all descendants; kthread protected");
    process(103, 101, "new-child", 0, 1030, 10, 512);
    write_file("101/task/101/children", "102 103\n"); guard_tick(.5);
    check(hits == 2 && lastpid == 103, "descendants re-resolved every tick");

    reset(); add("pid:1 rss >= 0 -> kill"); add("pid:102 rss >= 0 -> kill");
    char rule[256];
    process(getpid(), getppid(), "mtop", 0, 500, 10, 512);
    snprintf(rule, sizeof rule, "pid:%d rss >= 0 -> kill", getpid()); add(rule);
    process(getppid(), 1, "parent", 0, 600, 10, 512);
    snprintf(rule, sizeof rule, "pid:%d rss >= 0 -> kill", getppid()); add(rule);
    guard_tick(0); check(!hits, "init, self, parent, kthreads protected");

    reset(); add("pid:101 rss > 0.1% -> term"); guard_tick(0); check(hits == 1, "rss percent of MemTotal");
    reset(); add("pid:101 mem > 0.1% -> term"); guard_tick(0); check(hits == 1, "mem percentage");
    reset(); add("system swap >= 50% -> notify"); guard_tick(0); check(info(0).fired == 1, "swap percent of SwapTotal");

    reset(); add("system memavail < 700M for 1s -> notify"); guard_tick(0); guard_tick(1);
    check(info(0).fired == 1, "system pending and firing");
    guard_tick(2); check(info(0).fired == 1, "system stays fired while true");
    write_file("meminfo", "MemTotal: 1048576 kB\nMemAvailable: 900000 kB\n");
    guard_tick(3); guard_tick(3.5);
    write_file("meminfo", "MemTotal: 1048576 kB\nMemAvailable: 1 kB\n"); guard_tick(4); guard_tick(5);
    check(info(0).fired == 1, "short false period cannot re-arm");
    write_file("meminfo", "MemTotal: 1048576 kB\nMemAvailable: 900000 kB\n"); guard_tick(6); guard_tick(7);
    write_file("meminfo", "MemTotal: 1048576 kB\nMemAvailable: 1 kB\n"); guard_tick(8); guard_tick(9);
    check(info(0).fired == 2, "system re-arms after full false duration");

    reset(); add("system memavail < 700M -> kill largest rss of user:1234");
    guard_tick(0); check(hits == 1 && lastpid != 1 && lastpid != 102 && lastsig == SIGKILL, "largest target respects protections and user");
    reset();
    {
        char savedp[8192], pp[8192];

        snprintf(savedp, sizeof savedp, "%s/pressure/memory.saved", root);
        snprintf(pp, sizeof pp, "%s/pressure/memory", root);
        assert(!rename(pp, savedp));
        add("system psi >= 0 -> notify"); guard_tick(0);
        check(info(0).state == GUARD_IDLE, "missing fixture PSI stays idle");
        assert(!rename(savedp, pp));
    }

    reset(); add("pid:101 rss > 1M -> term"); guard_set_enabled(0, 0); guard_tick(0);
    check(!hits && info(0).state == GUARD_DISABLED, "disabled rules do not act");
    guard_set_enabled(0, 1); guard_tick(1); check(hits == 1, "enabled rule resumes");
    check(guard_remove(0) == 0 && !guard_count() && guard_tick(2) == 0, "remove last rule");
}
static void extra_engine_tests(void)
{
    char path[8192], output[1024], err[256];
    reset(); add("pid:101 rss > 0 -> term, kill after 0s");
    guard_tick(0); guard_tick(.25); check(hits == 2 && lastsig == SIGKILL, "zero escalation delay is supported");
    reset(); add("system memavail < 1G -> kill largest rss");
    write_file("meminfo", "MemTotal: 1048576 kB\n"); guard_tick(0);
    check(!hits && info(0).state == GUARD_IDLE, "absent MemAvailable is not zero");
    reset(); add("system swap >= 0 -> kill largest rss");
    write_file("meminfo", "MemTotal: 1048576 kB\nSwapTotal: 100 kB\n"); guard_tick(0);
    check(!hits && info(0).state == GUARD_IDLE, "absent SwapFree cannot authorize action");
    reset(); add("pid:101 fds >= 2 -> term");
    snprintf(path, sizeof path, "%s/101/fd", root); assert(!mkdir(path, 0700) || errno == EEXIST);
    write_file("101/fd/0", ""); write_file("101/fd/1", ""); guard_tick(0);
    check(hits == 1 && info(0).value == 2, "fds only counted for matching process");
    reset(); add("pid:101 threads >= 2 -> cont"); guard_tick(0);
    check(hits == 1 && lastsig == SIGCONT, "threads and cont");
    reset(); add("system memavail < 1G -> term largest cpu of user:1234");
    guard_tick(0); check(!hits, "largest CPU needs a previous sample");
    process(101, 100, "Stress-worker", 0, 1010, 10 + (unsigned long long)sysconst()->hz, 512);
    guard_tick(1); check(hits == 1 && lastpid == 101, "largest CPU uses guard samples");

    reset(); add("pid:101 rss > 0 -> term, kill after 1s");
    guard_set_dry_run(1); guard_tick(0); guard_set_dry_run(0); guard_tick(1);
    check(!hits && strstr(guard_log_line(1), "would kill"), "simulated TERM cannot escalate into real KILL");
    reset(); add("pid:101 rss > 0 -> term, kill after 1s");
    guard_tick(0); guard_set_enabled(0, 0); guard_tick(.5); guard_set_enabled(0, 1); guard_tick(1);
    check(hits == 1, "disabling cancels an outstanding escalation");

    reset(); add("pid:101 rss > 0 -> stop"); add("pid:101 rss > 0 -> term");
    guard_set_kill_fn(recycle_after_signal); guard_tick(0);
    check(hits == 1, "identity rechecked between two actions in the same tick");

    reset(); add("pid:101 io >= 0 -> term");
    write_file("101/io", "read_bytes: 0\ncancelled_write_bytes: 100\n");
    guard_tick(0); guard_tick(1); check(!hits, "cancelled writes are not write_bytes");

    reset(); add("pid:101 rss > 1T -> notify"); guard_tick(0);
    char saved[8192]; snprintf(path, sizeof path, "%s/101/stat", root);
    snprintf(saved, sizeof saved, "%s/101/stat.saved", root);
    assert(!rename(path, saved)); assert(!mkdir(path, 0700)); guard_tick(.25);
    check(!guard_alive() && info(0).matched == 0, "unreadable process is unknown, not gone");
    assert(!rmdir(path)); assert(!rename(saved, path)); guard_tick(.5);
    check(info(0).matched == 1, "readable process recovers after transient failure");
    assert(!unlink(path)); guard_tick(.75); check(guard_alive(), "missing process ends headless lifetime");

    reset(); process(104, 101, "thread-child", 0, 1040, 10, 1024);
    snprintf(path, sizeof path, "%s/101/task/199", root); assert(!mkdir(path, 0700));
    write_file("101/task/199/children", "104\n");
    add("children-of:100 rss > 3M -> term"); guard_tick(0);
    check(hits == 1 && lastpid == 104, "children of non-leader threads are discovered");

    reset(); process(103, 101, "Stress-second", 0, 1030, 10, 512);
    snprintf(path, sizeof path, "%s/exec-output", root); setenv("MTOP_TEST_EXEC", path, 1);
    add("name:^Stress rss > 0 -> exec \"printf '%s|%s|%s\\n' \\\"$MTOP_PID\\\" \\\"$MTOP_VALUE\\\" \\\"$MTOP_RULE\\\" >> \\\"$MTOP_TEST_EXEC\\\"; sleep 0.2\"");
    guard_tick(0); poll(NULL, 0, 50); guard_tick(.25);
    check(info(0).fired == 1, "at most one running exec per rule");
    check(slurp(path, output, sizeof output) > 0 && strstr(output, "|2097152|") && strstr(output, "name:^Stress rss"), "exec receives PID, value and normalised rule env");
    poll(NULL, 0, 250); guard_tick(1); poll(NULL, 0, 250); guard_tick(1.25);
    check(info(0).fired == 2, "exec is reaped and next matched identity can act");
    reset(); unlink(path); add("pid:101 rss > 0 -> exec \"echo bad > \\\"$MTOP_TEST_EXEC\\\"\"");
    guard_set_dry_run(1); guard_tick(0);
    check(access(path, F_OK) < 0 && info(0).fired == 1, "dry exec never starts shell");
    (void)err;
}
static int log_has(const char *needle)
{
    for (int i = 0; i < guard_log_count(); i++)
        if (strstr(guard_log_line(i), needle))
            return 1;
    return 0;
}

/* 1.1: cgroup:, per-process net, psi.*, stall triggers and guard_kick(). */
static void new_metric_tests(void)
{
    int fds[4];

    /* cgroup: every process in the path or below it. */
    reset(); add("cgroup:/test.slice rss > 1M -> term");
    guard_tick(0);
    check(hits == 1 && lastpid == 101 && info(0).matched == 1, "cgroup matches at or below the path");
    reset(); add("cgroup:/other.slice rss > 1M -> notify"); guard_tick(0);
    check(info(0).fired == 1 && info(0).worst_pid == 102, "cgroup selects another subtree");
    reset(); add("cgroup:/test rss > 1M -> term"); guard_tick(0);
    check(!hits && info(0).matched == 0, "cgroup path respects component boundaries");
    reset(); add("cgroup:worker.scope rss > 1M -> notify"); guard_tick(0);
    check(info(0).fired == 1, "short cgroup path uses the display form");

    /* net is -1 (unknown) under a fixture root: it never satisfies a rule. */
    reset(); add("pid:101 net > 0 -> term"); guard_tick(0); guard_tick(1);
    check(!hits && info(0).state != GUARD_FIRED && !strcmp(info(0).unit, "B/s"),
          "unknown net never fires");

    /* psi.cpu, psi.mem, psi.io and psi (alias of psi.mem). */
    reset(); write_file("pressure/cpu",
                        "some avg10=7.25 avg60=1.00 avg300=0.50 total=1000000\n"
                        "full avg10=0.00 avg60=0.00 avg300=0.00 total=0\n");
    add("system psi.cpu > 5 -> notify"); guard_tick(0);
    check(info(0).fired == 1 && info(0).value == 7.25, "psi.cpu reads the some avg10");
    reset(); write_file("pressure/memory",
                        "some avg10=4.50 avg60=2.00 avg300=1.00 total=2000000\n"
                        "full avg10=1.50 avg60=0.50 avg300=0.25 total=1000000\n");
    add("system psi.mem > 4 -> notify"); guard_tick(0);
    check(info(0).fired == 1 && info(0).value == 4.5, "psi.mem reads memory some avg10");
    reset(); write_file("pressure/memory",
                        "some avg10=4.50 avg60=2.00 avg300=1.00 total=2000000\n"
                        "full avg10=1.50 avg60=0.50 avg300=0.25 total=1000000\n");
    add("system psi > 4 -> notify"); guard_tick(0);
    check(info(0).fired == 1, "psi is an alias of psi.mem");
    reset(); write_file("pressure/io",
                        "some avg10=3.25 avg60=1.50 avg300=0.75 total=3000000\n"
                        "full avg10=2.00 avg60=1.00 avg300=0.50 total=1500000\n");
    add("system psi.io > 3 -> notify"); guard_tick(0);
    check(info(0).fired == 1 && info(0).value == 3.25, "psi.io reads io some avg10");

    /* stall.* fallback: total= sampled every tick, window delta in ms. */
    reset(); write_file("pressure/memory",
                        "some avg10=0.00 avg60=0.00 avg300=0.00 total=0\n"
                        "full avg10=0.00 avg60=0.00 avg300=0.00 total=0\n");
    add("system stall.mem > 150ms in 1s -> notify");
    guard_tick(0);
    check(info(0).state == GUARD_ARMED && info(0).fired == 0, "stall waits for a full window");
    check(log_has("sampling total="), "fallback writes one info line");
    check(guard_poll_fds(fds, 4) == 0, "fixture root registers no kernel trigger");
    write_file("pressure/memory",
               "some avg10=0.00 avg60=0.00 avg300=0.00 total=1000000\n"
               "full avg10=0.00 avg60=0.00 avg300=0.00 total=0\n");
    guard_tick(1);
    check(info(0).fired == 1 && info(0).value > 900 && info(0).value < 1100,
          "stall fires when the window delta passes the threshold");
    guard_tick(2);
    check(info(0).fired == 1 && info(0).state == GUARD_FIRED,
          "one quiet sample does not re-arm yet");
    guard_tick(3);
    check(info(0).fired == 1 && info(0).state == GUARD_ARMED,
          "stall re-arms after one full quiet window");
    write_file("pressure/memory",
               "some avg10=0.00 avg60=0.00 avg300=0.00 total=2000000\n"
               "full avg10=0.00 avg60=0.00 avg300=0.00 total=0\n");
    guard_tick(4);
    check(info(0).fired == 2, "stall fires again after re-arming");

    /* .full uses the full line; a us threshold is converted. */
    reset(); write_file("pressure/memory",
                        "some avg10=0.00 avg60=0.00 avg300=0.00 total=0\n"
                        "full avg10=0.00 avg60=0.00 avg300=0.00 total=0\n");
    add("system stall.mem.full > 150ms in 1s -> notify");
    guard_tick(0);
    write_file("pressure/memory",
               "some avg10=0.00 avg60=0.00 avg300=0.00 total=0\n"
               "full avg10=0.00 avg60=0.00 avg300=0.00 total=1000000\n");
    guard_tick(1);
    check(info(0).fired == 1, "stall.mem.full reads the full counter");
    reset(); write_file("pressure/io",
                        "some avg10=0.00 avg60=0.00 avg300=0.00 total=0\n"
                        "full avg10=0.00 avg60=0.00 avg300=0.00 total=0\n");
    add("system stall.io > 100us in 500ms -> notify");
    guard_tick(0);
    write_file("pressure/io",
               "some avg10=0.00 avg60=0.00 avg300=0.00 total=100000\n"
               "full avg10=0.00 avg60=0.00 avg300=0.00 total=0\n");
    guard_tick(.5);
    check(info(0).fired == 1 && info(0).value > 90 && info(0).value < 110,
          "stall.io us threshold and 500ms window");

    /* guard_kick() runs a tick that is not due yet. */
    reset(); guard_set_interval(10); add("pid:101 rss > 3M -> notify");
    guard_tick(10);
    process(101, 100, "Stress-worker", 0, 1010, 10, 1024);
    guard_tick(10.5);
    check(info(0).fired == 0, "the interval suppresses an early tick");
    guard_kick();
    guard_tick(10.5);
    check(info(0).fired == 1, "guard_kick runs the tick at once");
}

static void json_log_tests(void)
{
    char buf[16384];
    FILE *f;

    proc_root_set(root);
    /* Fired event from the fake kill hook: every field in the contract. */
    reset(); f = tmpfile(); assert(f);
    guard_set_json_log(f);
    add("pid:101 rss > 1M -> term");
    guard_tick(0);
    read_stream(f, buf, sizeof buf);
    check(strstr(buf, "\"event\":\"fired\"") != NULL, "json fired event");
    check(strstr(buf, "\"action\":\"term\"") != NULL, "json action");
    check(strstr(buf, "\"pid\":101") != NULL, "json pid");
    check(strstr(buf, "\"comm\":\"Stress-worker\"") != NULL, "json comm");
    check(strstr(buf, "\"rule\":\"pid:101 rss > 1M for 0s -> term\"") != NULL, "json rule");
    check(strstr(buf, "\"value\":2097152") != NULL, "json value");
    check(strstr(buf, "\"unit\":\"B\"") != NULL, "json unit");
    check(strstr(buf, "\"message\":\"") != NULL && strstr(buf, "term 101") != NULL,
          "json message carries the text log line");
    check(buf[0] == '{' && buf[strlen(buf) - 1] == '\n', "json is one line per event");
    check(strchr(buf, '\n') && strchr(strchr(buf, '\n') + 1, '\n') != NULL,
          "pending and fired are separate lines");
    guard_set_json_log(NULL); fclose(f);

    /* Dry run says would_fire and leaves the target alone. */
    reset(); f = tmpfile(); assert(f);
    guard_set_json_log(f); guard_set_dry_run(1);
    add("pid:101 rss > 0 -> kill");
    guard_tick(0);
    check(!hits, "dry json does not signal");
    read_stream(f, buf, sizeof buf);
    check(strstr(buf, "\"event\":\"would_fire\"") != NULL &&
          strstr(buf, "\"action\":\"kill\"") != NULL, "json would_fire");
    guard_set_json_log(NULL); fclose(f);

    /* A refusing hook produces an error event, not a fired one. */
    reset(); f = tmpfile(); assert(f);
    guard_set_json_log(f); guard_set_kill_fn(refuse);
    add("pid:101 rss > 0 -> term");
    guard_tick(0);
    read_stream(f, buf, sizeof buf);
    check(strstr(buf, "\"event\":\"error\"") != NULL &&
          strstr(buf, "\"action\":\"term\"") != NULL, "json error event");
    check(strstr(buf, "\"event\":\"fired\"") == NULL, "json error is not fired");
    guard_set_json_log(NULL); fclose(f);

    /* child_exit from the launched test. */
    {
        char *args[] = { "sh", "-c", "exit 0", NULL };
        char err[256];

        reset(); f = tmpfile(); assert(f);
        guard_set_json_log(f);
        check(guard_spawn(args, err, sizeof err) > 0, "spawn for child_exit");
        check(guard_run_headless(2) == 0, "headless exits with the child");
        read_stream(f, buf, sizeof buf);
        check(strstr(buf, "\"event\":\"child_exit\"") != NULL &&
              strstr(buf, "exited with status 0") != NULL, "json child_exit");
        guard_set_json_log(NULL); fclose(f);
    }
}

static void growth_tests(void)
{
    int max_used = 0;

    reset();
    add("name:^short$ cpu >= 0 -> notify");
    guard_set_interval(.05);
    for (int i = 0; i < 10000; i++) {
        int pid = 100000 + i;
        char path[8192];

        process(pid, 100, "short", 0, (unsigned long long)pid, 10, 0);
        guard_tick(2.0 * i);
        if ((int)guard_table_used() > max_used)
            max_used = (int)guard_table_used();
        snprintf(path, sizeof path, "%s/%d/stat", root, pid);
        unlink(path);
        snprintf(path, sizeof path, "%s/%d/status", root, pid);
        unlink(path);
        snprintf(path, sizeof path, "%s/%d", root, pid);
        rmdir(path);
    }
    /* Two ticks: mark the last identity gone, then reclaim it. */
    guard_tick(20000);
    guard_tick(20002);
    check(max_used <= 64, "short-lived identities do not grow the table");
    check(guard_table_used() <= 64, "sample table is reclaimed after the processes exit");
    check(guard_table_capacity() <= 256, "sample table capacity stays bounded");
}

static int wait_comm(pid_t pid, const char *want)
{
    char path[64];

    snprintf(path, sizeof path, "/proc/%d/comm", (int)pid);
    for (int i = 0; i < 200; i++) {
        char buf[64];

        if (slurp(path, buf, sizeof buf) > 0) {
            buf[strcspn(buf, "\n")] = 0;
            if (!strcmp(buf, want))
                return 1;
        }
        poll(NULL, 0, 10);
    }
    return 0;
}

static int wait_gone(pid_t pid)
{
    char path[64];

    snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
    for (int i = 0; i < 300; i++) {
        char buf[4096];

        /* A reaped process has no /proc row. A brief zombie is normal when
         * the reparented guard is between exit and init's wait(); the bug
         * was a zombie parented to mtop for as long as mtop lived. */
        if (slurp(path, buf, sizeof buf) <= 0)
            return 1;
        poll(NULL, 0, 10);
    }
    return 0;
}

static void write_guard_state(int pid, const char *rule)
{
    char path[8192];
    FILE *f;

    snprintf(path, sizeof path, "%s/mtop/%d.guard", root, pid);
    f = fopen(path, "w");
    assert(f);
    assert(!chmod(path, 0600));
    fprintf(f, "pid=%d\nstarttime=%llu\n", pid, proc_starttime(pid));
    if (rule)
        fprintf(f, "rule=%s\n", rule);
    fclose(f);
}

static void remote_keep_tests(void)
{
    char err[256], path[8192]; guard_remote_t remotes[8];
    int status;
    pid_t live = fork();

    assert(live >= 0);
    if (!live) { execlp("sleep", "sleep", "5", (char *)NULL); _exit(127); }
    proc_root_set("/proc");
    check(wait_comm(live, "sleep"), "non-guard child has exec'd");
    write_guard_state(live, "pid:1 rss >= 0 -> notify");

    /* A live process that is not our guard (or is protected) is hidden but
     * its state file is kept until the identity is provably dead. */
    check(guard_remote_list(remotes, 8) == 0, "non-guard live identity is hidden");
    snprintf(path, sizeof path, "%s/mtop/%d.guard", root, live);
    check(access(path, F_OK) == 0, "live non-guard state file is kept");
    check(guard_remote_stop(live, err, sizeof err) < 0, "non-guard identity is never signalled");

    write_guard_state(getpid(), "pid:1 rss >= 0 -> notify");
    snprintf(path, sizeof path, "%s/mtop/%d.guard", root, getpid());
    check(guard_remote_list(remotes, 8) == 0, "protected identity is hidden");
    check(access(path, F_OK) == 0, "protected identity state file is kept");
    unlink(path);

    /* Without procfs nothing can be verified: keep and hide, never unlink. */
    write_guard_state(live, "pid:1 rss >= 0 -> notify");
    snprintf(path, sizeof path, "%s/mtop/%d.guard", root, live);
    proc_root_set(root);
    check(guard_remote_list(remotes, 8) == 0, "synthetic root hides live entries");
    check(access(path, F_OK) == 0, "synthetic root keeps the state file");
    proc_root_set("/proc");

    kill(live, SIGTERM);
    waitpid(live, &status, 0);
    guard_remote_list(remotes, 8);
    check(access(path, F_OK) < 0, "state file removed once the identity is dead");
}

static void detach_tests(void)
{
    char err[256], path[8192], text[512]; guard_remote_t remotes[8];
    proc_root_set("/proc"); reset();
    pid_t owned = fork(); assert(owned >= 0);
    if (!owned) { execlp("sleep", "sleep", "5", (char *)NULL); _exit(127); }
    wait_comm(owned, "sleep");
    char rule[256]; snprintf(rule, sizeof rule, "pid:%d rss >= 0 -> notify", owned); add(rule);
    guard_set_dry_run(1); guard_set_interval(.05);
    FILE *jf = tmpfile(); assert(jf); guard_set_json_log(jf);
    int bg = guard_detach(3, err, sizeof err);
    if (bg < 0) fprintf(stderr, "detach failed: %s\n", err);
    check(bg > 0 && !guard_count(), "detach transfers rules after state handshake");
    if (bg > 0) {
        int n = guard_remote_list(remotes, 8), found = 0;
        for (int i = 0; i < n; i++) if (remotes[i].pid == bg) found = remotes[i].nrules == 1;
        check(found, "remote list validates detached identity and rules");
        check(!guard_remote_attach(bg, err, sizeof err) && guard_count() == 1 && guard_dry_run(), "attach stops guard and restores dry-run rules");
        check(wait_gone(bg), "detached guard exits without leaving a zombie");
        n = guard_remote_list(remotes, 8); check(n == 0, "detached state removed on exit");
        snprintf(path, sizeof path, "%s/mtop/%d.guard.jsonl", root, bg);
        {
            char json[8192];

            check(slurp(path, json, sizeof json) > 0 &&
                  strstr(json, "\"event\":") != NULL,
                  "detached guard wrote <state file>.jsonl");
            check(access(path, F_OK) == 0, "detached JSON log is kept after exit");
            unlink(path);
        }
    }
    guard_set_json_log(NULL);
    fclose(jf);
    guard_clear();
    /* A different inode with the canonical executable name remains
     * recognisable after replacing/rebuilding the original binary. */
    snprintf(path, sizeof path, "%s/probe", root); assert(!mkdir(path, 0700));
    char command[16384], probe[8192];
    snprintf(probe, sizeof probe, "%s/probe/mtop", root);
    snprintf(command, sizeof command, "cp /proc/%d/exe %s", getpid(), probe); assert(system(command) == 0);
    char *args[] = {probe, "--remote-probe", NULL};
    int copied = guard_spawn(args, err, sizeof err); check(copied > 0, "launch copied mtop image");
    if (copied > 0) {
        snprintf(path, sizeof path, "%s/mtop/%d.guard", root, copied);
        FILE *copy_state = fopen(path, "w"); assert(copy_state); assert(!chmod(path, 0600));
        fprintf(copy_state, "pid=%d\nstarttime=%llu\n", copied, proc_starttime(copied)); fclose(copy_state);
        check(!guard_remote_stop(copied, err, sizeof err), "remote stop recognises another mtop image inode");
        for (int i = 0; i < 100 && !guard_child_reaped(text, sizeof text); i++) poll(NULL, 0, 10);
        check(guard_child_status() == 143, "copied guard was stopped");
        guard_remote_list(remotes, 8); check(access(path, F_OK) < 0, "copied guard stale state removed");
    }
    /* A state file pointing to a process we own, but not to mtop, is stale. */
    snprintf(path, sizeof path, "%s/mtop/%d.guard", root, owned);
    FILE *f = fopen(path, "w"); assert(f); chmod(path, 0600);
    fprintf(f, "pid=%d\nstarttime=%llu\nrule=%s\n", owned, proc_starttime(owned), rule); fclose(f);
    check(guard_remote_stop(owned, err, sizeof err) < 0 && !kill(owned, 0), "non-mtop identity is never remotely signalled");
    guard_remote_list(remotes, 8); check(access(path, F_OK) == 0, "live non-mtop state file kept");
    kill(owned, SIGTERM); waitpid(owned, NULL, 0);
    guard_remote_list(remotes, 8); check(access(path, F_OK) < 0, "state file removed after the identity dies");
    snprintf(path, sizeof path, "%s/mtop", root); assert(!chmod(path, 0777)); add(rule);
    check(guard_detach(1, err, sizeof err) < 0 && guard_count() == 1, "writable state directory refused without losing rules");
    assert(!chmod(path, 0700));
    /* Truncated / malicious state files never bypass the identity check. */
    snprintf(text, sizeof text, "pid=999999999\nstarttime=1\n");
    write_file("mtop/999999999.guard", text);
    snprintf(path, sizeof path, "%s/mtop/999999999.guard", root); chmod(path, 0600);
    guard_remote_list(remotes, 8); check(access(path, F_OK) < 0, "dead PID state removed");
}
static void spawn_tests(void)
{
    char err[256], line[256];
    proc_root_set("/proc"); reset();
    char *bad[] = {"/___mtop_no_such_executable___", NULL};
    check(guard_spawn(bad, err, sizeof err) < 0 && strstr(err, "No such file"), "spawn reports exec errno");
    char *args[] = {"sh", "-c", "printf child-output; exit 3", NULL};
    check(guard_spawn(args, err, sizeof err) > 0, "spawn child");
    check(guard_run_headless(2) == 3 && guard_child_status() == 3, "child status drives headless without rules");
    check(!guard_child_reaped(line, sizeof line), "child summary only once");
    char output[128]; check(slurp(guard_child_log(), output, sizeof output) > 0 && strstr(output, "child-output"), "child output redirected to log");
    unlink(guard_child_log());
}
int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--remote-probe")) { sleep(3); return 0; }
    char template[] = "/tmp/mtop-guard-unit-XXXXXX", cmd[8192];
    char *dir = mkdtemp(template); assert(dir); snprintf(root, sizeof root, "%s", dir);
    snprintf(cmd, sizeof cmd, "cp -R tests/fixtures/guard/. %s", root); assert(system(cmd) == 0);
    setenv("XDG_RUNTIME_DIR", root, 1);
    proc_root_set(root); guard_init(); parser_tests(); engine_tests(); extra_engine_tests(); new_metric_tests(); spawn_tests(); json_log_tests(); growth_tests(); detach_tests(); remote_keep_tests(); guard_free();
    snprintf(cmd, sizeof cmd, "rm -rf %s", root); assert(system(cmd) == 0);
    printf("guard: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
