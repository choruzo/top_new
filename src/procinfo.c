/*
 * procinfo.c - detail of one process. Phase 5 contract stub: identity and
 * the stat basics only, every other have_* is PI_NO. The data side
 * replaces it.
 */
#include <stdlib.h>
#include <string.h>

#include "procinfo.h"

procinfo_t *procinfo_open(int pid, unsigned long long starttime)
{
    procinfo_t *pi = calloc(1, sizeof *pi);

    if (!pi)
        return NULL;
    pi->pid = pid;
    pi->starttime = starttime;
    pi->alive = 1;
    pi->read_rate = pi->write_rate = -1.0;
    procinfo_refresh(pi, 0.0);
    return pi;
}

int procinfo_refresh(procinfo_t *pi, double now)
{
    proc_t p;

    (void)now;
    if (!pi->alive)
        return -1;
    if (read_one_proc_ex(pi->pid, &p, 0) != 0 || p.starttime != pi->starttime) {
        pi->alive = 0;
        return -1;
    }
    memcpy(pi->comm, p.comm, sizeof pi->comm);
    pi->state = p.state;
    pi->ppid = p.ppid;
    pi->ruid = pi->euid = p.uid;
    pi->priority = p.priority;
    pi->nice = p.nice;
    pi->nthreads = p.nthreads;
    pi->vsize = p.vsize;
    pi->rss = p.rss;
    pi->utime = p.utime;
    pi->stime = p.stime;
    return 0;
}

void procinfo_close(procinfo_t *pi)
{
    if (!pi)
        return;
    free(pi->env);
    free(pi->threads);
    free(pi);
}

const char *cgroup_get(int pid, unsigned long long starttime)
{
    (void)pid; (void)starttime;
    return "";
}

void cgroup_gc(const proc_t *procs, size_t n) { (void)procs; (void)n; }
void cgroup_free(void) {}
