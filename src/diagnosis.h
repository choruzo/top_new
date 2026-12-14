#ifndef MTOP_DIAGNOSIS_H
#define MTOP_DIAGNOSIS_H

#include "timeline_internal.h"

/* One finding per rule, with an optional line of process evidence. */
typedef struct {
    char text[128], detail[128];
} finding_t;

typedef struct {
    finding_t items[METRICS + 1];
    int count, incomplete, rss_ready;
    unsigned seconds;
} diagnosis_t;

extern const char *const diagnosis_name[METRICS];
extern const unsigned diagnosis_limit[METRICS];

void diagnose(frame_t *frame, diagnosis_t *out);

#endif
