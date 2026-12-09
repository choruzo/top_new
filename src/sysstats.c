/*
 * sysstats.c - phase 6 contract stub: every source empty, no history
 * values. The data side replaces it.
 */
#include <string.h>

#include "sysstats.h"

static const char *root = "/sys";
static const char *const names[] = {
    "cpu", "mem", "swap", "load", "net.rx", "net.tx", "disk.rd", "disk.wr",
    "psi.cpu", "psi.mem", "psi.io", "temp"
};
static const char *const units[] = {
    "%", "%", "%", "", "B/s", "B/s", "B/s", "B/s", "%", "%", "%", "C"
};
#define NMETRICS ((int)(sizeof names / sizeof names[0]))

void sysstats_init(sysstats_t *ss) { memset(ss, 0, sizeof *ss); }
void sysstats_free(sysstats_t *ss) { memset(ss, 0, sizeof *ss); }

void sysstats_refresh(sysstats_t *ss, const snapshot_t *s, unsigned need,
                      double now)
{
    (void)ss; (void)s; (void)need; (void)now;
}

void sys_root_set(const char *r) { root = r; }
const char *sys_root(void) { return root; }

int hist_find(const char *name)
{
    int i;

    for (i = 0; i < NMETRICS; i++)
        if (strcmp(names[i], name) == 0)
            return i;
    return -1;
}

int hist_metrics(void) { return NMETRICS; }
const char *hist_name(int id) { return id >= 0 && id < NMETRICS ? names[id] : ""; }
const char *hist_unit(int id) { return id >= 0 && id < NMETRICS ? units[id] : ""; }
void hist_enable(int id) { (void)id; }
void hist_disable(int id) { (void)id; }
unsigned hist_needs(void) { return 0; }
void hist_push(const snapshot_t *s, const sysstats_t *ss) { (void)s; (void)ss; }
int hist_count(int id) { (void)id; return 0; }
double hist_value(int id, int k) { (void)id; (void)k; return 0.0; }
void hist_free(void) {}
