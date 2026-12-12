/*
 * test_proc.c - unit tests for the stat fields added in phase 2: ppid (field
 * 4) and flags (field 9), plus the PROC_F_KTHREAD marker. The fixture root is
 * an ordinary directory, so the uid still comes from status.
 */
#define _GNU_SOURCE

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "proc.h"
#include "util.h"

static int g_checks;
static int g_failures;

static void check(int cond, const char *name)
{
    g_checks++;
    if (cond) {
        printf("ok   %s\n", name);
    } else {
        printf("FAIL %s\n", name);
        g_failures++;
    }
}

static pid_t start_sleeper(void)
{
    pid_t pid = fork();

    if (pid == 0) {
        execlp("sleep", "sleep", "30", (char *)NULL);
        _exit(127);
    }
    return pid;
}

static void write_stat(const char *root, int pid, unsigned long long start)
{
    char dir[512], path[600];
    FILE *f;

    snprintf(dir, sizeof dir, "%s/%d", root, pid);
    if (mkdir(dir, 0700) != 0 && errno != EEXIST) {
        perror(dir);
        return;
    }
    snprintf(path, sizeof path, "%s/stat", dir);
    f = fopen(path, "w");
    if (!f)
        return;
    fprintf(f,
            "%d (victim) S %d 0 0 0 0 0 0 0 0 0 0 0 0 0 20 0 1 0 "
            "%llu 10000000 100 0 0\n", pid, (int)getpid(), start);
    fclose(f);
}

static void signal_tests(void)
{
    char root[] = "/tmp/mtop-proc-XXXXXX";
    char cmd[600];
    pid_t child;
    unsigned long long start;
    int status, before, after;

    if (!mkdtemp(root)) {
        perror("mkdtemp");
        g_failures++;
        return;
    }

    /* Synthetic root: both checks are refused before the real syscall. */
    child = start_sleeper();
    check(child > 0, "signal: start own child");
    if (child > 0) {
        proc_root_set("/proc");
        start = proc_starttime(child);
        write_stat(root, child, start);
        proc_root_set(root);
        errno = 0;
        check(proc_signal_checked(child, start, SIGTERM) == -1 &&
              errno == EPERM, "synthetic root refuses a signal");
        check(waitpid(child, &status, WNOHANG) == 0,
              "synthetic root leaves the child alive");
        errno = 0;
        before = getpriority(PRIO_PROCESS, child);
        errno = 0;
        check(proc_renice_checked(child, start, 10) == -1 &&
              errno == EPERM, "synthetic root refuses setpriority");
        errno = 0;
        after = getpriority(PRIO_PROCESS, child);
        check(before == after, "synthetic root leaves nice unchanged");
        kill(child, SIGKILL);
        waitpid(child, &status, 0);
    }

    /* Real /proc: the starttime still guards against a recycled PID. */
    proc_root_set("/proc");
    child = start_sleeper();
    check(child > 0, "signal: start real child");
    if (child > 0) {
        start = proc_starttime(child);
        errno = 0;
        check(proc_signal_checked(child, start + 1, SIGTERM) == -1 &&
              errno == ESRCH, "wrong starttime is ESRCH");
        check(waitpid(child, &status, WNOHANG) == 0,
              "wrong starttime does not signal");
        check(proc_signal_checked(child, start, SIGTERM) == 0,
              "matching starttime signals the child");
        waitpid(child, &status, 0);
        check(WIFSIGNALED(status) && WTERMSIG(status) == SIGTERM,
              "real child received SIGTERM");
    }

    snprintf(cmd, sizeof cmd, "rm -rf %s", root);
    if (system(cmd) != 0)
        g_failures++;
}

int main(void)
{
    proc_t p;
    unsigned long long st = 0, a, b, c;

    proc_root_set("tests/fixtures/basic");
    sysconst_init();

    memset(&p, 0, sizeof p);
    check(proc_parse_stat_line("42 (comm)", &p, &a) == -1,
          "stat line ending at ')' is rejected");
    check(proc_parse_statm_line("1 2", &a, &b, &c) == -1,
          "short statm line is rejected");

    errno = 0;
    check(proc_starttime_ex(99999, &st) == -1 && errno == ENOENT,
          "missing process keeps ENOENT");
    errno = 0;
    check(proc_starttime_ex(2, &st) == 0 && errno == 0,
          "existing process starttime");

    check(read_one_proc_ex(2, &p, 0) == 0, "read kthreadd");
    check(p.pid == 2, "pid parsed");
    check(p.ppid == 0, "ppid parsed (field 4)");
    check((p.flags & PROC_F_KTHREAD) != 0, "kthread flag set (field 9)");
    check(p.comm[0] == 'k', "comm still parsed");

    check(read_one_proc_ex(3, &p, 0) == 0, "read ordinary process");
    check(p.ppid == 3, "ordinary ppid parsed");
    check((p.flags & PROC_F_KTHREAD) == 0, "ordinary process is not kthread");
    check(p.nthreads == 1, "nthreads parsed (field 20)");
    check(proc_count_fds(3) == 3, "fd count from <proc-root>/<pid>/fd");
    check(proc_count_fds(9999) == -1, "missing fd directory");

    signal_tests();

    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
