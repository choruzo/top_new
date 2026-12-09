/* Optional collector passes, kept separate from main's baseline --bench. */
#include "snapshot.h"
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <sys/resource.h>
int main(int argc, char **argv)
{
    const struct {
        const char *name;
        unsigned need;
    } passes[] = {{"baseline", 0},
                  {"SHR", PROC_NEED_SHR},
                  {"IO", PROC_NEED_IO},
                  {"FDS", PROC_NEED_FDS},
                  {"SMAPS", PROC_NEED_SMAPS},
                  {"CGROUP (warm)", PROC_NEED_CGROUP},
                  {"THREADS", PROC_NEED_THREADS},
                  {"all extras", PROC_NEED_IO | PROC_NEED_FDS | PROC_NEED_SMAPS | PROC_NEED_CGROUP |
                                     PROC_NEED_THREADS}};
    int frames = argc > 1 ? atoi(argv[1]) : 30;
    snapshot_t s;
    struct rusage ru;
    if (frames < 1)
        return 1;
    sysconst_init();
    snapshot_init(&s);
    for (size_t p = 0; p < sizeof passes / sizeof passes[0]; p++) {
        double start, total = 0, max = 0;
        snapshot_refresh_ex(&s, 'N', passes[p].need);
        for (int i = 0; i < frames; i++) {
            double elapsed;
            start = mono();
            snapshot_refresh_ex(&s, 'N', passes[p].need);
            elapsed = mono() - start;
            total += elapsed;
            if (elapsed > max)
                max = elapsed;
        }
        getrusage(RUSAGE_SELF, &ru);
        printf("%-14s %5zu rows %8.3f ms/frame max %8.3f RSS %ld KiB\n", passes[p].name, s.nprocs,
               total * 1000 / frames, max * 1000, ru.ru_maxrss);
    }
    snapshot_free(&s);
    return 0;
}
