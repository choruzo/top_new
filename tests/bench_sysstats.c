/*
 * bench_sysstats.c - cost of sysstats_refresh() for each source alone and
 * for all of them together, with the cgroup cache and the hwmon list warm.
 * Run with `make bench-sysstats` (optional frame count as argv[1]).
 */
#include <stdio.h>
#include <stdlib.h>

#include "procinfo.h"
#include "snapshot.h"
#include "sysstats.h"
#include "util.h"

static int cmp_double(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;

    return x < y ? -1 : x > y;
}

int main(int argc, char **argv)
{
    static const struct {
        const char *name;
        unsigned need;
    } passes[] = {
        { "disk",    SYS_NEED_DISK },
        { "net",     SYS_NEED_NET },
        { "psi",     SYS_NEED_PSI },
        { "temp",    SYS_NEED_TEMP },
        { "cgroups", SYS_NEED_CGROUPS },
        { "all",     SYS_NEED_DISK | SYS_NEED_NET | SYS_NEED_PSI |
                     SYS_NEED_TEMP | SYS_NEED_CGROUPS },
    };
    int frames = argc > 1 ? atoi(argv[1]) : 300;
    double *times;
    snapshot_t snap;
    sysstats_t ss;
    size_t p;
    int i;

    if (frames < 1)
        return 1;
    times = malloc((size_t)frames * sizeof *times);
    if (!times)
        return 1;

    sysconst_init();
    snapshot_init(&snap);
    sysstats_init(&ss);

    /* Warm the process list and the cgroup cache once. */
    for (i = 0; i < 5; i++) {
        snapshot_refresh_ex(&snap, 'N', PROC_NEED_CGROUP);
        cgroup_gc(snap.procs, snap.nprocs);
    }
    printf("%zu processes, %d CPUs\n", snap.nprocs, snap.ncpu);

    for (p = 0; p < sizeof passes / sizeof passes[0]; p++) {
        double sum = 0.0;
        int n = frames;

        for (i = 0; i < 5; i++)
            sysstats_refresh(&ss, &snap, passes[p].need, mono());
        for (i = 0; i < n; i++) {
            double start = mono();

            sysstats_refresh(&ss, &snap, passes[p].need, start);
            times[i] = (mono() - start) * 1e6; /* microseconds */
            sum += times[i];
        }
        qsort(times, (size_t)n, sizeof *times, cmp_double);
        printf("%-8s avg %7.2f us  med %7.2f us  p95 %7.2f us"
               "  (disks %d nets %d temps %d cgroups %d)\n",
               passes[p].name, sum / n, times[n / 2],
               times[(int)(n * 0.95)], ss.ndisks, ss.nnets, ss.ntemps,
               ss.ncgroups);
    }

    sysstats_free(&ss);
    snapshot_free(&snap);
    cgroup_free();
    hist_free();
    free(times);
    return 0;
}
