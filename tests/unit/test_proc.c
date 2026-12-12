/*
 * test_proc.c - unit tests for the stat fields added in phase 2: ppid (field
 * 4) and flags (field 9), plus the PROC_F_KTHREAD marker. The fixture root is
 * an ordinary directory, so the uid still comes from status.
 */
#define _GNU_SOURCE

#include <errno.h>
#include <stdio.h>
#include <string.h>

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

    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
