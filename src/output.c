/*
 * output.c - --json / --csv. Phase 7 contract stub: prints nothing useful.
 * The data side replaces it.
 */
#include "output.h"

void output_json(FILE *f, const snapshot_t *s)
{
    fprintf(f, "{\"procs\":[],\"nprocs\":%zu}\n", s->nprocs);
}

void output_csv(FILE *f, const snapshot_t *s, int first_frame)
{
    (void)s;
    if (first_frame)
        fprintf(f, "pid\n");
}
