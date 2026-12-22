/*
 * sysstats.h - system-wide data for the phase 6 panels: block devices,
 * network interfaces, pressure stall information, temperatures and
 * per-cgroup totals, plus a history of any of these metrics for the graph
 * panel. Each source is only read when some panel asks for it (SYS_NEED_*),
 * so a layout without those panels costs nothing.
 *
 * Arrays only grow; a steady state does not allocate. Rates are per second
 * against the previous refresh (-1 on the first one).
 *
 * Temperatures are expensive (one sysfs read per sensor, about 11 ms on a
 * laptop), so they are re-read at most once every 2 seconds (SYS_TEMP_PERIOD
 * in the .c file). Between reads the previous ss->temps values are kept, and
 * a sensor appearing/disappearing forces a rediscovery and an immediate
 * read.
 */
#ifndef MTOP_SYSSTATS_H
#define MTOP_SYSSTATS_H

#include <stddef.h>

#include "snapshot.h"

/*
 * Need flags, in the same unsigned as PROC_NEED_* (panel needs() returns
 * both): bits 16 and up are system sources.
 */
#define SYS_NEED_DISK    (1u << 16)   /* /proc/diskstats               */
#define SYS_NEED_NET     (1u << 17)   /* /proc/net/dev                 */
#define SYS_NEED_PSI     (1u << 18)   /* /proc/pressure/{cpu,memory,io} */
#define SYS_NEED_TEMP    (1u << 19)   /* /sys/class/hwmon              */
#define SYS_NEED_CGROUPS (1u << 20)   /* sums over the snapshot; the
                                         caller must also have asked
                                         for PROC_NEED_CGROUP          */
#define SYS_NEED_GPU     (1u << 21)   /* 1.1: /sys/class/drm/card*        */
#define SYS_NEED_MASK    (0xffu << 16)

typedef struct {
    char name[32];              /* "sda", "nvme0n1"                       */
    double rd_bps, wr_bps;      /* bytes/s                                */
    double rd_iops, wr_iops;    /* completed requests/s                   */
    double util;                /* % of time busy (io_ticks), 0..100      */
    unsigned long long rd_bytes, wr_bytes;  /* totals since boot          */
} disk_stat_t;

typedef struct {
    char name[32];              /* "eth0", "wlan0"                        */
    double rx_bps, tx_bps;      /* bytes/s                                */
    double rx_pps, tx_pps;      /* packets/s                              */
    unsigned long long rx_bytes, tx_bytes;  /* totals                     */
    unsigned long long rx_errs, tx_errs, rx_drop, tx_drop;
    int up;                     /* operstate "up" (1), down (0), -1 unknown */
} net_stat_t;

typedef struct {
    int have;                   /* file exists and parsed                 */
    double some10, some60, some300;   /* %                                */
    double full10, full60, full300;   /* % (cpu "full" may be 0/absent)   */
} psi_t;

typedef struct {
    char chip[32];              /* hwmon "name": "coretemp", "k10temp"    */
    char label[48];             /* tempN_label or "tempN"                 */
    double celsius;
    double high, crit;          /* 0 = unknown                            */
} temp_stat_t;

typedef struct {
    char name[64];              /* short cgroup name (cgroup_get())      */
    char label[64];             /* "docker web-1", "" = use name         */
    double cpu;                 /* sum of %CPU of its processes           */
    unsigned long long rss;     /* sum of RSS, bytes                      */
    int nprocs;
} cg_stat_t;

/*
 * 1.1: one GPU (a DRM card with a device, connectors like card0-DP-1 left
 * out). Everything comes from sysfs, no vendor library: amdgpu has
 * gpu_busy_percent and mem_info_vram_*; i915/xe have no busy figure in
 * sysfs (busy stays -1, the per-process fdinfo numbers still work);
 * nvidia's proprietary driver exposes almost nothing (name and driver
 * only). Unknown numbers are -1 (or 0 for the byte totals).
 */
typedef struct {
    char card[16];              /* "card0"                                */
    char name[48];              /* product name if sysfs has one, else
                                   "vendor:device" ("1002:73bf")          */
    char driver[16];            /* "amdgpu", "i915", "xe", "nouveau",
                                   "nvidia"...                            */
    double busy;                /* %, -1 unknown                          */
    unsigned long long vram_used, vram_total;   /* bytes, 0 unknown       */
    double freq_mhz, freq_max_mhz;              /* -1 unknown             */
    double temp;                /* C (hwmon of the card), -1 unknown      */
    double power_w;             /* W (hwmon power1_average/input), -1     */
} gpu_stat_t;

typedef struct sysstats {
    disk_stat_t *disks;  int ndisks;    /* whole disks, no partitions,
                                           no loop/ram devices           */
    net_stat_t *nets;    int nnets;     /* "lo" last                     */
    psi_t psi_cpu, psi_mem, psi_io;
    temp_stat_t *temps;  int ntemps;
    cg_stat_t *cgroups;  int ncgroups;  /* sorted by cpu, then rss, desc */
    gpu_stat_t *gpus;    int ngpus;     /* 1.1, SYS_NEED_GPU; card order */
} sysstats_t;

void sysstats_init(sysstats_t *ss);
void sysstats_free(sysstats_t *ss);

/* Read the sources in need (SYS_NEED_*; other bits ignored) and, if
 * SYS_NEED_CGROUPS, sum s per cgroup. now = mono() seconds. */
void sysstats_refresh(sysstats_t *ss, const snapshot_t *s, unsigned need,
                      double now);

/* Root of sysfs, "/sys" by default (MTOP_SYS_ROOT or --sys-root), so the
 * tests can use fixtures, like proc_root for /proc. */
void sys_root_set(const char *root);
const char *sys_root(void);

/* ---- history (graph panel) ------------------------------------------- */

#define HIST_LEN 300            /* samples kept per metric */

/*
 * Metric names: "cpu" (total %), "mem" (used %), "swap" (used %), "load"
 * (1 min), "net.rx", "net.tx" (bytes/s, all interfaces but lo), "disk.rd",
 * "disk.wr" (bytes/s, all disks), "psi.cpu", "psi.mem", "psi.io" (some
 * avg10 %), "temp" (hottest sensor, C), "gpu" (1.1: busiest GPU %). Returns the id or -1.
 */
int hist_find(const char *name);
int hist_metrics(void);                 /* number of metric ids           */
const char *hist_name(int id);
const char *hist_unit(int id);          /* "%", "B/s", "C", ""            */

/* Start/stop recording a metric (a graph panel showing it). Counted, so
 * two panels on the same metric enable it twice. */
void hist_enable(int id);
void hist_disable(int id);

/* SYS_NEED_* the enabled metrics need. */
unsigned hist_needs(void);

/* Shared by graphs and time machine. Returns 0 for missing samples. */
int hist_sample(const snapshot_t *s, const sysstats_t *ss, int id, double *value);

/* Append one sample of every enabled metric (call after sysstats_refresh). */
void hist_push(const snapshot_t *s, const sysstats_t *ss);

int hist_count(int id);                 /* valid samples, <= HIST_LEN     */
double hist_value(int id, int k);       /* k = 0 oldest .. count-1 newest */

void hist_free(void);

#endif /* MTOP_SYSSTATS_H */
