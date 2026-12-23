#ifndef MTOP_DIAGNOSIS_H
#define MTOP_DIAGNOSIS_H

#include "timeline_internal.h"

/* One finding per rule, with an optional line of process evidence. The
 * other fields carry the same evidence for JSON and for the actions of the
 * health view. pid is 0 when no process is involved. */
typedef struct {
    char text[128], detail[128];
    const char *rule;       /* "cpu", "psi_mem", "rss_growth", "net_rx"... */
    const char *unit;       /* "percent", "bytes" or "bytes_per_second"    */
    int metric;             /* CPU..PSI_IO, or DIAG_RSS_GROWTH             */
    double value, limit;    /* limit: the value that was reached           */
    unsigned seconds;       /* how long the evidence spans                 */
    uint64_t pid, start;
    char name[32];
    double usage;           /* of that process: % CPU, bytes/s or RSS      */
} finding_t;

/* Settings: the resource limits (indexed as header_t.value, tenths of a
 * percent), then the three that do not belong to one resource. */
enum { DIAG_RSS_GROWTH = METRICS, DIAG_SECONDS, DIAG_SETTINGS };

typedef struct {
    finding_t items[METRICS + 1];
    int count, incomplete, rss_ready;
    unsigned seconds;
} diagnosis_t;

extern const char *const diagnosis_name[METRICS];
/* 0 = that check is off. RX and TX are the smallest increase, in bytes/s. */
extern unsigned long long diagnosis_limit[DIAG_SETTINGS];

/*
 * Change one setting from its text, as in "alert.NAME = VALUE": cpu, ram,
 * gpu, disk, psi_cpu, psi_mem, psi_io (1 to 100 %), net_rx, net_tx,
 * rss_growth (bytes with K, M or G) and seconds (5 to 60); "off" disables
 * any but seconds. Returns 0, or -1 with a message.
 */
int diagnosis_set(const char *name, const char *value, char *err, size_t cap);

void diagnose(frame_t *frame, diagnosis_t *out);

#endif
