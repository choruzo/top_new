/* Reproducible guard measurements. Only owned sleeper children are signalled. */
#define _GNU_SOURCE
#include "guard.h"
#include "util.h"
#include <assert.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
static void configure(int n, int names, const pid_t *pids)
{
    char rule[256], err[256];
    guard_free(); guard_init();
    for (int i = 0; i < n; i++) {
        if (names) snprintf(rule, sizeof rule, "name:^__mtop_bench_no_match_%d$ rss > 1T -> notify", i);
        else snprintf(rule, sizeof rule, "pid:%d rss > 1T -> notify", pids[i]);
        assert(guard_add(rule, err, sizeof err) >= 0);
    }
}
int main(void)
{
    pid_t pids[5]; char summary[160];
    sysconst_init();
    for (int i = 0; i < 5; i++) {
        pids[i] = fork(); assert(pids[i] >= 0);
        if (!pids[i]) { sleep(30); _exit(0); }
    }
    for (int names = 0; names <= 1; names++) for (int n = 0; n <= 5; n += n ? 4 : 1) {
        configure(n, names, pids);
        double clock = 0; int iterations = 2000;
        guard_tick(clock); clock += .25;
        double t0 = mono();
        for (int i = 0; i < iterations; i++, clock += .25) guard_tick(clock);
        printf("%s %d rules: %.3f us/due tick (%d samples)\n", names ? "name scan" : "pid", n,
               (mono() - t0) * 1e6 / iterations, iterations);
    }
    configure(1, 0, pids);
    pid_t bg = fork(); assert(bg >= 0); double start = mono();
    if (!bg) { guard_init(); _exit(guard_run_headless(4)); }
    struct rusage usage; int status;
    assert(wait4(bg, &status, 0, &usage) == bg);
    double cpu = usage.ru_utime.tv_sec + usage.ru_stime.tv_sec + (usage.ru_utime.tv_usec + usage.ru_stime.tv_usec) / 1e6;
    snprintf(summary, sizeof summary, "idle headless, 1 pid, 250ms: %.5fs CPU / %.3fs wall = %.4f%% of one core", cpu, mono() - start, cpu / (mono() - start) * 100);
    puts(summary);
    for (int i = 0; i < 5; i++) { kill(pids[i], SIGTERM); waitpid(pids[i], NULL, 0); }
    guard_free(); return 0;
}
