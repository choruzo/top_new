#ifndef MTOP_TIMELINE_H
#define MTOP_TIMELINE_H

#include "snapshot.h"

int timeline_init(int minutes, const char *record, const char *replay);
int timeline_free(void);
unsigned timeline_needs(void);
int timeline_push(const snapshot_t *s, double now);
int timeline_open(void);
int timeline_health(void);
int timeline_alerts(void);
/* Print a report per sample, as text or as JSON lines. Returns the number
 * of alerts printed. */
unsigned long timeline_diagnose(int json);
/* A forked guard keeps the history but not the parent's open files. */
void timeline_after_fork(void);
int timeline_recording(void);
int timeline_active(void);

/* What a key asks from the UI, about a live process or alert. */
enum { TIMELINE_NONE, TIMELINE_PROCESS, TIMELINE_RULE };
typedef struct {
    int pid;
    unsigned long long start;
    char rule[128];         /* TIMELINE_RULE: a rule ready to edit */
} timeline_request_t;
int timeline_key(int key, timeline_request_t *req);
/* Back to the live list. */
void timeline_close(void);
/* The process is gone: show it in the process list of the sample. */
void timeline_locate(int pid, unsigned long long start);
void timeline_draw(void);
void timeline_print(void);
double timeline_due(void);
int timeline_tick(double now);

#endif
