/*
 * sysinfo.h - global system data from /proc/stat, /proc/meminfo,
 * /proc/loadavg and /proc/uptime, including the CPU delta between frames.
 *
 * The previous /proc/stat sample lives in a sysinfo_state_t owned by the
 * caller (see snapshot.c); nothing here knows about drawing.
 */
#ifndef MTOP_SYSINFO_H
#define MTOP_SYSINFO_H

/* Raw jiffies from the aggregate "cpu" line of /proc/stat. */
typedef struct {
    unsigned long long user, nice, system, idle, iowait, irq, softirq, steal;
} cpustat_t;

/* Values from /proc/meminfo, all in kB. */
typedef struct {
    unsigned long long total, free_, avail, buffers, cached, sreclaim;
    unsigned long long swap_total, swap_free;
} meminfo_t;

/*
 * One "cpuN" line of <root>/stat, kept in file order. `id` is the N; it can
 * have holes when CPUs are hotplugged, so callers must match by id, never by
 * position.
 */
typedef struct {
    int id;
    cpustat_t st;
} cpu_line_t;

/* Growable array of cpu_line_t, reused across frames. */
typedef struct {
    cpu_line_t *items;
    int n;
    int cap;
} cpu_lines_t;

/* Per-frame carry-over state. */
typedef struct {
    cpustat_t cpu_prev;
    int have_cpu_prev;
} sysinfo_state_t;

void sysinfo_state_init(sysinfo_state_t *st);

void cpu_lines_init(cpu_lines_t *l);
void cpu_lines_free(cpu_lines_t *l);

unsigned long long cpu_total(const cpustat_t *c);
void read_cpustat(cpustat_t *c);
void read_meminfo(meminfo_t *m);
void read_load_uptime(double load[3], double *uptime);

/*
 * The two-sample formula used for both the aggregate line and each cpuN
 * line: percentages of the elapsed jiffies (us, ni, sy, idle+iowait, wa, hi,
 * si, st), 0 when there is no elapsed time.
 */
void cpu_pct_from_delta(const cpustat_t *now, const cpustat_t *prev,
                        double pct[8]);

/*
 * Read all global counters for one frame.
 *
 *   m           filled from /proc/meminfo
 *   load        three load averages
 *   uptime      seconds since boot
 *   cpu_pct     eight percentages: us, ni, sy, id, wa, hi, si, st
 *   delta_total total jiffies elapsed since the previous frame
 *   lines       if not NULL, receives the raw current sample of every cpuN
 *               line, read in the same single pass over <root>/stat
 *
 * On the first call the previous sample is treated as all zeroes, so the
 * percentages and delta cover the whole uptime (same as top on startup).
 */
void sysinfo_refresh_lines(sysinfo_state_t *st, meminfo_t *m, double load[3],
                           double *uptime, double cpu_pct[8],
                           unsigned long long *delta_total,
                           cpu_lines_t *lines);

/* Same as sysinfo_refresh_lines() without the per-core raw samples. */
void sysinfo_refresh(sysinfo_state_t *st, meminfo_t *m, double load[3],
                     double *uptime, double cpu_pct[8],
                     unsigned long long *delta_total);

#endif /* MTOP_SYSINFO_H */
