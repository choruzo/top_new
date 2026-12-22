#ifndef MTOP_TIMELINE_INTERNAL_H
#define MTOP_TIMELINE_INTERNAL_H

#include <stdint.h>
#include <stdio.h>

#define TIMELINE_MAGIC "MTOPTM02"

enum { CPU, RAM, GPU, DISK, RX, TX, PSI_CPU, PSI_MEM, PSI_IO, METRICS };
typedef struct {
    uint64_t epoch_ms, elapsed_ms, count, value[METRICS];
} header_t;
typedef struct {
    uint64_t pid, start, cpu, rss, read, write;
    char name[32];
} row_t;
_Static_assert(sizeof(header_t) == 96 && sizeof(row_t) == 80, "record layout");

typedef struct frame {
    struct frame *prev, *next;
    double when;
    int64_t offset;
    header_t h;
    row_t *rows;
    int sorted;
} frame_t;

/* For replay, rows are loaded on demand. Release temporary lookbacks. */
int timeline_load_rows(frame_t *f);
void timeline_release_rows(frame_t *f);

/* Oldest sample in memory, or the first of the open recording. */
frame_t *timeline_first(void);
/* Append one live sample to a recording, with its time relative to base
 * (ms). Returns 0, or -1 if anything could not be written. */
int timeline_write(FILE *out, const frame_t *f, uint64_t base);

#endif
