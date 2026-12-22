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
void timeline_key(int key);
void timeline_draw(void);
void timeline_print(void);
double timeline_due(void);
int timeline_tick(double now);

#endif
