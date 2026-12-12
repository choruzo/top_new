/*
 * snapshot.h - everything the UI needs to draw one frame. Collection and
 * drawing meet here and nowhere else: the UI only reads a snapshot (plus
 * asking for a re-sort), never /proc.
 *
 * One snapshot_t is expected at a time; its procs array points at a buffer
 * owned internally and reused across frames.
 */
#ifndef MTOP_SNAPSHOT_H
#define MTOP_SNAPSHOT_H

#include <stddef.h>

#include "proc.h"
#include "sysinfo.h"

/* One CPU line ("cpuN") of /proc/stat, as percentages of that core. */
typedef struct {
    double pct[8];              /* us ni sy id wa hi si st, % */
    double busy;                /* 100 - idle - iowait, %     */
    int id;                     /* N of "cpuN"; with hotplug the array
                                   index and the id can differ       */
} cpu_core_t;

typedef struct {
    meminfo_t mem;              /* /proc/meminfo, kB          */
    double load[3];             /* /proc/loadavg              */
    double uptime;              /* /proc/uptime, seconds      */
    double cpu_pct[8];          /* us ni sy id wa hi si st, % */
    int nrun, nsleep, nstop, nzomb;
    proc_t *procs;              /* sorted process list        */
    size_t nprocs;
    int ncpu;                   /* online CPUs                */
    cpu_core_t *cores;          /* one per cpuN line, in order */
    int ncores;                 /* 0 until the data is there   */
    const struct sysstats *sys; /* phase 6 sources (sysstats.h);
                                   NULL until the first refresh */
    /* phase 8: /proc is restricted (hidepid=1/2 or a container that hides
     * other users' processes): SNAP_RESTRICT_* bits, 0 = full view. */
    int restricted;
    int ndenied;                /* processes seen but unreadable this frame */
    /* PROC_NEED_* the frame was collected with, so machine-readable output
     * knows which optional fields actually hold data (never guess from the
     * columns, which may have changed after collection). */
    unsigned need;
} snapshot_t;

enum {
    SNAP_RESTRICT_HIDEPID = 1 << 0, /* /proc mounted with hidepid>=1      */
    SNAP_RESTRICT_NOSTAT  = 1 << 1  /* /proc/stat or meminfo unreadable    */
};

/* Comparator over processes, for sorting by any column. */
typedef int (*proc_cmp_fn)(const proc_t *a, const proc_t *b);

/* Zero the snapshot and its internal collector state. Call once. */
void snapshot_init(snapshot_t *s);

/* Release the buffers held by the collector. */
void snapshot_free(snapshot_t *s);

/*
 * Collect one frame and sort procs by sort_key ('P', 'M', 'T', 'N').
 * This is the old refresh_data() without any selection/UI logic. It asks for
 * the data the default view shows (including SHR).
 */
void snapshot_refresh(snapshot_t *s, int sort_key);

/*
 * Same with an explicit set of PROC_NEED_* flags, so a collector that does not
 * draw the SHR column can skip /proc/<pid>/statm entirely.
 */
void snapshot_refresh_ex(snapshot_t *s, int sort_key, unsigned need);

/* Re-sort the current procs array without touching /proc. */
void snapshot_sort(snapshot_t *s, int sort_key);

/*
 * Re-sort with an arbitrary comparator (column table). cmp returns <0 when a
 * goes before b in ascending order; descending reverses it. Ties are broken
 * by pid so the order is stable between frames.
 */
void snapshot_sort_by(snapshot_t *s, proc_cmp_fn cmp, int descending);

/*
 * Test hook for the fuzz/replay harnesses: 1 when a mountinfo/mounts line
 * marks /proc with hidepid=1/2/invisible/noaccess.
 */
int snapshot_mount_line_hidepid(const char *line);

#endif /* MTOP_SNAPSHOT_H */
