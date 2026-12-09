/*
 * watch.c - watched processes. Phase 3 contract stub: the table works but
 * watch_update() does not sample yet. The data side replaces it.
 */
#include <string.h>

#include "watch.h"

static watch_t table[WATCH_MAX];
static int nwatch;
static char name_pat[64];

int watch_add(int pid, unsigned long long starttime, const char *comm)
{
    watch_t *w;

    if (watch_contains(pid))
        return 1;
    if (nwatch >= WATCH_MAX)
        return -1;
    w = &table[nwatch++];
    memset(w, 0, sizeof *w);
    w->pid = pid;
    w->starttime = starttime;
    w->alive = 1;
    if (comm) {
        strncpy(w->comm, comm, sizeof w->comm - 1);
    }
    return 0;
}

int watch_remove(int pid)
{
    int i;

    for (i = 0; i < nwatch; i++)
        if (table[i].pid == pid) {
            memmove(&table[i], &table[i + 1],
                    (size_t)(nwatch - i - 1) * sizeof table[0]);
            nwatch--;
            return 0;
        }
    return -1;
}

int watch_contains(int pid)
{
    int i;

    for (i = 0; i < nwatch; i++)
        if (table[i].pid == pid)
            return 1;
    return 0;
}

void watch_set_name(const char *pattern)
{
    strncpy(name_pat, pattern ? pattern : "", sizeof name_pat - 1);
}

const char *watch_name(void) { return name_pat; }

void watch_update(const snapshot_t *s) { (void)s; }

int watch_count(void) { return nwatch; }
const watch_t *watch_get(int i) { return (i >= 0 && i < nwatch) ? &table[i] : NULL; }

double watch_value(const watch_t *w, int m, int k)
{
    int slot = (w->head - w->count + k + WATCH_HIST) % WATCH_HIST;

    return w->hist[m][slot];
}

int watch_take_event(char *buf, size_t n)
{
    (void)buf; (void)n;
    return 0;
}

void watch_forget_dead(void) {}

void watch_free(void) { nwatch = 0; }
