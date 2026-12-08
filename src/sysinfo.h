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

/* Per-frame carry-over state. */
typedef struct {
    cpustat_t cpu_prev;
    int have_cpu_prev;
} sysinfo_state_t;

void sysinfo_state_init(sysinfo_state_t *st);

unsigned long long cpu_total(const cpustat_t *c);
void read_cpustat(cpustat_t *c);
void read_meminfo(meminfo_t *m);
void read_load_uptime(double load[3], double *uptime);

/*
 * Read all global counters for one frame.
 *
 *   m           filled from /proc/meminfo
 *   load        three load averages
 *   uptime      seconds since boot
 *   cpu_pct     eight percentages: us, ni, sy, id, wa, hi, si, st
 *   delta_total total jiffies elapsed since the previous frame
 *
 * On the first call the previous sample is treated as all zeroes, so the
 * percentages and delta cover the whole uptime (same as top on startup).
 */
void sysinfo_refresh(sysinfo_state_t *st, meminfo_t *m, double load[3],
                     double *uptime, double cpu_pct[8],
                     unsigned long long *delta_total);

#endif /* MTOP_SYSINFO_H */
