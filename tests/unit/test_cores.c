/*
 * test_cores.c - unit tests for per-core CPU percentages and hotplug. Two
 * fake /proc roots ("a" and "b") feed the same snapshot, so frame 2 is a real
 * delta: cpu1 and cpu3 disappear and the remaining ids are not contiguous.
 */
#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "snapshot.h"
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

static void check_pct(double got, double want, const char *name)
{
    double d = got - want;

    if (d < 0)
        d = -d;
    g_checks++;
    if (d < 0.01) {
        printf("ok   %s (%.2f)\n", name, got);
    } else {
        printf("FAIL %s: got %.3f, want %.3f\n", name, got, want);
        g_failures++;
    }
}

int main(void)
{
    snapshot_t s;

    proc_root_set("tests/fixtures/cores/a");
    sysconst_init();
    snapshot_init(&s);

    /* Frame 1: average since boot for every cpuN line. */
    snapshot_refresh_ex(&s, 'N', 0);
    check(s.ncores == 4, "first frame sees 4 cores");
    check(s.cores != NULL, "first frame exposes cores");
    if (s.cores && s.ncores == 4) {
        check_pct(s.cores[0].pct[0], 10.0, "A cpu0 user");
        check_pct(s.cores[0].pct[2], 5.0, "A cpu0 system");
        check_pct(s.cores[0].pct[3], 85.0, "A cpu0 idle+iowait");
        check_pct(s.cores[0].pct[4], 5.0, "A cpu0 iowait");
        check_pct(s.cores[0].busy, 15.0, "A cpu0 busy");
        check_pct(s.cores[1].pct[0], 20.0, "A cpu1 user");
        check_pct(s.cores[1].busy, 30.0, "A cpu1 busy");
        check_pct(s.cores[2].pct[0], 5.0, "A cpu2 user");
        check_pct(s.cores[2].busy, 7.5, "A cpu2 busy");
        check_pct(s.cores[3].pct[0], 30.0, "A cpu3 user");
        check_pct(s.cores[3].busy, 45.0, "A cpu3 busy");
    }

    /* Frame 2: cpu1 and cpu3 are gone; cpu0 and cpu2 must match by id. */
    proc_root_set("tests/fixtures/cores/b");
    snapshot_refresh_ex(&s, 'N', 0);
    check(s.ncores == 2, "hotplug frame sees 2 cores");
    check(s.cores != NULL, "hotplug frame exposes cores");
    if (s.cores && s.ncores == 2) {
        check_pct(s.cores[0].pct[0], 10.0, "B cpu0 user delta");
        check_pct(s.cores[0].pct[2], 5.0, "B cpu0 system delta");
        check_pct(s.cores[0].pct[3], 85.0, "B cpu0 idle+iowait delta");
        check_pct(s.cores[0].pct[4], 5.0, "B cpu0 iowait delta");
        check_pct(s.cores[0].busy, 15.0, "B cpu0 busy delta");
        check_pct(s.cores[1].pct[0], 30.0, "B cpu2 user delta");
        check_pct(s.cores[1].pct[2], 15.0, "B cpu2 system delta");
        check_pct(s.cores[1].pct[3], 55.0, "B cpu2 idle+iowait delta");
        check_pct(s.cores[1].pct[4], 25.0, "B cpu2 iowait delta");
        check_pct(s.cores[1].busy, 45.0, "B cpu2 busy delta");
    }

    /* Frame 3: same counters, no elapsed jiffies -> zeroes, not garbage. */
    snapshot_refresh_ex(&s, 'N', 0);
    check(s.ncores == 2, "stable frame keeps 2 cores");
    if (s.cores && s.ncores == 2) {
        check_pct(s.cores[0].pct[0], 0.0, "stable cpu0 user is 0");
        check_pct(s.cores[0].busy, 0.0, "stable cpu0 busy is 0");
    }

    snapshot_free(&s);

    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
