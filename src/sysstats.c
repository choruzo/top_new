/*
 * sysstats.c - system-wide sources for the phase 6 panels: block devices,
 * network interfaces, pressure stall information, temperatures and per-cgroup
 * totals. Each source is read only when a panel or the history asks for it.
 *
 * Everything lives in module statics (mtop is single-threaded and expects one
 * sysstats_t). Arrays only grow: after the first few frames a steady state
 * does not allocate. Previous samples are kept per device/interface name and
 * dropped when the device disappears, so a replugged USB disk starts again
 * with its first-frame rates (-1).
 */
#define _GNU_SOURCE

#include "sysstats.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "container.h"
#include "procinfo.h"
#include "util.h"

#define IO_BUF_SIZE 131072      /* one read of diskstats              */
#define NET_BUF_SIZE 65536      /* one read of net/dev                */
#define TEMP_REDISCOVER 30.0    /* seconds between hwmon rescans      */
#define TEMP_PERIOD 2.0         /* seconds between sensor value reads */
#define NET_OPER_PERIOD 5.0     /* seconds between operstate reads    */
#define GPU_REDISCOVER 10.0     /* seconds between DRM card rescans   */
#define GPU_MAX_FREQ 8          /* i915/xe frequency files per card   */

/* ------------------------------------------------------------------ */
/* sysfs root                                                          */
/* ------------------------------------------------------------------ */

static char g_sys_root[MTOP_PATH_MAX] = "/sys";
static int g_sys_root_ready;
static int g_sys_root_dirty;    /* caches that depend on the root      */

void sys_root_set(const char *root)
{
    size_t len;

    if (!root || !*root)
        root = "/sys";
    len = strlen(root);
    if (len >= sizeof g_sys_root)
        len = sizeof g_sys_root - 1;
    if (strncmp(g_sys_root, root, len) != 0 || g_sys_root[len] != '\0') {
        memcpy(g_sys_root, root, len);
        g_sys_root[len] = '\0';
        while (len > 1 && g_sys_root[len - 1] == '/')
            g_sys_root[--len] = '\0';
        g_sys_root_dirty = 1;
    }
    g_sys_root_ready = 1;
}

const char *sys_root(void)
{
    if (!g_sys_root_ready) {
        const char *env = getenv("MTOP_SYS_ROOT");

        sys_root_set(env && *env ? env : "/sys");
    }
    return g_sys_root;
}

static int sys_path(char *buf, size_t cap, const char *fmt, ...)
{
    va_list ap;
    int n, m;

    n = snprintf(buf, cap, "%s/", sys_root());
    if (n < 0 || (size_t)n >= cap)
        return -1;
    va_start(ap, fmt);
    m = vsnprintf(buf + n, cap - (size_t)n, fmt, ap);
    va_end(ap);
    if (m < 0 || (size_t)m >= cap - (size_t)n)
        return -1;
    return 0;
}

/* Same formatting without the sysfs prefix, for paths built during discovery. */
static int fmt_path(char *buf, size_t cap, const char *fmt, ...)
{
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(buf, cap, fmt, ap);
    va_end(ap);
    return n < 0 || (size_t)n >= cap ? -1 : 0;
}

/* Bounded string copy: the source may be longer than the field. */
static void copy_str(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src);

    if (n >= cap)
        n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/* Read a number (millidegrees, mainly) from a small sysfs file. */
static int read_double_file(const char *path, double *out)
{
    char buf[64];
    char *end;
    double v;

    if (slurp(path, buf, sizeof buf) < 0)
        return -1;
    v = strtod(buf, &end);
    if (end == buf)
        return -1;
    *out = v;
    return 0;
}

/* Read a byte/Hz counter from a small sysfs file. */
static int read_ull_file(const char *path, unsigned long long *out)
{
    char buf[64];
    char *end;
    unsigned long long v;

    if (slurp(path, buf, sizeof buf) < 0)
        return -1;
    v = strtoull(buf, &end, 10);
    if (end == buf)
        return -1;
    *out = v;
    return 0;
}

/* ------------------------------------------------------------------ */
/* private state                                                       */
/* ------------------------------------------------------------------ */

/* Capacities live here because the public structs only carry the counts. */
static int g_cap_disks, g_cap_nets, g_cap_temps, g_cap_cgroups, g_cap_gpus;

static void reset_sources(void);

/* ------------------------------------------------------------------ */
/* disks                                                               */
/* ------------------------------------------------------------------ */

typedef struct {
    char name[32];
    unsigned long long rd, wr, rd_iops, wr_iops, io_ticks;
    double t;
    int have;
    int whole;          /* result of <sys_root>/block/<name>            */
    int whole_known;
    int seen;
} disk_prev_t;

static disk_prev_t *g_dprev;
static int g_ndprev, g_capdprev;

static disk_prev_t *disk_prev_get(const char *name)
{
    disk_prev_t *e;
    int i;

    for (i = 0; i < g_ndprev; i++) {
        if (strcmp(g_dprev[i].name, name) == 0) {
            g_dprev[i].seen = 1;
            return &g_dprev[i];
        }
    }

    if (g_ndprev == g_capdprev) {
        int cap = g_capdprev ? g_capdprev * 2 : 32;
        disk_prev_t *p = realloc(g_dprev, (size_t)cap * sizeof *p);

        if (!p)
            return NULL;
        g_dprev = p;
        g_capdprev = cap;
    }
    e = &g_dprev[g_ndprev++];
    memset(e, 0, sizeof *e);
    copy_str(e->name, sizeof e->name, name);
    e->seen = 1;
    return e;
}

static void disk_prev_prune(void)
{
    int i = 0;

    while (i < g_ndprev) {
        if (!g_dprev[i].seen) {
            memmove(&g_dprev[i], &g_dprev[i + 1],
                    (size_t)(g_ndprev - i - 1) * sizeof *g_dprev);
            g_ndprev--;
        } else {
            g_dprev[i].seen = 0;
            i++;
        }
    }
}

static int ensure_disks(sysstats_t *ss, int n)
{
    if (n <= g_cap_disks)
        return 0;
    if (n > 0) {
        int cap = g_cap_disks ? g_cap_disks : 8;
        disk_stat_t *p;

        while (cap < n)
            cap *= 2;
        p = realloc(ss->disks, (size_t)cap * sizeof *p);
        if (!p)
            return -1;
        ss->disks = p;
        g_cap_disks = cap;
    }
    return 0;
}

static int disk_is_whole(const char *name)
{
    char path[MTOP_PATH_MAX];
    struct stat st;

    if (sys_path(path, sizeof path, "block/%s", name) != 0)
        return 0;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static void disk_refresh(sysstats_t *ss, double now)
{
    static char buf[IO_BUF_SIZE];
    char *line, *save = NULL;
    int i;

    ss->ndisks = 0;
    for (i = 0; i < g_ndprev; i++)
        g_dprev[i].seen = 0;

    {
        char path[MTOP_PATH_MAX];

        if (proc_path(path, sizeof path, "diskstats") != 0)
            return;
        if (slurp(path, buf, sizeof buf) < 0)
            return;
    }

    for (line = strtok_r(buf, "\n", &save); line;
         line = strtok_r(NULL, "\n", &save)) {
        unsigned major, minor;
        char name[64];
        unsigned long long f[11];
        disk_prev_t *e;
        disk_stat_t *out;
        double dt;

        if (sscanf(line, "%u %u %63s "
                         "%llu %llu %llu %llu %llu %llu %llu %llu %llu %llu"
                         " %llu",
                   &major, &minor, name, &f[0], &f[1], &f[2], &f[3],
                   &f[4], &f[5], &f[6], &f[7], &f[8], &f[9], &f[10]) < 14)
            continue;
        (void)major;
        (void)minor;
        if (strncmp(name, "loop", 4) == 0 || strncmp(name, "ram", 3) == 0)
            continue;

        e = disk_prev_get(name);
        if (!e)
            break;
        if (!e->whole_known) {
            e->whole = disk_is_whole(name);
            e->whole_known = 1;
        }
        if (!e->whole)
            continue;

        if (ensure_disks(ss, ss->ndisks + 1) != 0)
            break;
        out = &ss->disks[ss->ndisks++];
        memset(out, 0, sizeof *out);
        copy_str(out->name, sizeof out->name, name);
        out->rd_bytes = f[2] * 512ULL;
        out->wr_bytes = f[6] * 512ULL;

        dt = now - e->t;
        if (!e->have) {
            out->rd_bps = out->wr_bps = -1.0;
            out->rd_iops = out->wr_iops = -1.0;
            out->util = 0.0;
        } else if (dt <= 0.0) {
            out->rd_bps = out->wr_bps = 0.0;
            out->rd_iops = out->wr_iops = 0.0;
            out->util = 0.0;
        } else {
            /* A decreasing counter is a reset (USB replug, driver reload):
             * report 0 for that counter instead of a huge negative rate. */
            out->rd_bps = f[2] >= e->rd ? (double)(f[2] - e->rd) * 512.0 / dt
                                        : 0.0;
            out->wr_bps = f[6] >= e->wr ? (double)(f[6] - e->wr) * 512.0 / dt
                                        : 0.0;
            out->rd_iops = f[0] >= e->rd_iops
                               ? (double)(f[0] - e->rd_iops) / dt : 0.0;
            out->wr_iops = f[4] >= e->wr_iops
                               ? (double)(f[4] - e->wr_iops) / dt : 0.0;
            if (f[9] >= e->io_ticks) {
                double util = (double)(f[9] - e->io_ticks) /
                              (dt * 1000.0) * 100.0;

                if (util < 0.0)
                    util = 0.0;
                else if (util > 100.0)
                    util = 100.0;
                out->util = util;
            } else {
                out->util = 0.0;
            }
        }

        e->rd = f[2];
        e->wr = f[6];
        e->rd_iops = f[0];
        e->wr_iops = f[4];
        e->io_ticks = f[9];
        e->t = now;
        e->have = 1;
    }

    disk_prev_prune();
}

/* ------------------------------------------------------------------ */
/* network interfaces                                                  */
/* ------------------------------------------------------------------ */

typedef struct {
    char name[32];
    unsigned long long rx_bytes, rx_packets, rx_errs, rx_drop;
    unsigned long long tx_bytes, tx_packets, tx_errs, tx_drop;
    double t;
    double op_at;
    int have;
    int up, up_valid;
    int seen;
} net_prev_t;

static net_prev_t *g_nprev;
static int g_nnprev, g_capnprev;

static net_prev_t *net_prev_get(const char *name)
{
    net_prev_t *e;
    int i;

    for (i = 0; i < g_nnprev; i++) {
        if (strcmp(g_nprev[i].name, name) == 0) {
            g_nprev[i].seen = 1;
            return &g_nprev[i];
        }
    }

    if (g_nnprev == g_capnprev) {
        int cap = g_capnprev ? g_capnprev * 2 : 16;
        net_prev_t *p = realloc(g_nprev, (size_t)cap * sizeof *p);

        if (!p)
            return NULL;
        g_nprev = p;
        g_capnprev = cap;
    }
    e = &g_nprev[g_nnprev++];
    memset(e, 0, sizeof *e);
    copy_str(e->name, sizeof e->name, name);
    e->seen = 1;
    return e;
}

static void net_prev_prune(void)
{
    int i = 0;

    while (i < g_nnprev) {
        if (!g_nprev[i].seen) {
            memmove(&g_nprev[i], &g_nprev[i + 1],
                    (size_t)(g_nnprev - i - 1) * sizeof *g_nprev);
            g_nnprev--;
        } else {
            g_nprev[i].seen = 0;
            i++;
        }
    }
}

static int ensure_nets(sysstats_t *ss, int n)
{
    if (n <= g_cap_nets)
        return 0;
    if (n > 0) {
        int cap = g_cap_nets ? g_cap_nets : 8;
        net_stat_t *p;

        while (cap < n)
            cap *= 2;
        p = realloc(ss->nets, (size_t)cap * sizeof *p);
        if (!p)
            return -1;
        ss->nets = p;
        g_cap_nets = cap;
    }
    return 0;
}

/* Read operstate at most every NET_OPER_PERIOD seconds. */
static int net_operstate(net_prev_t *e, double now)
{
    char path[MTOP_PATH_MAX], buf[32];

    if (e->up_valid && now - e->op_at < NET_OPER_PERIOD)
        return e->up;

    if (sys_path(path, sizeof path, "class/net/%s/operstate", e->name) == 0 &&
        slurp(path, buf, sizeof buf) >= 0) {
        size_t len = strlen(buf);

        while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r' ||
                           buf[len - 1] == ' '))
            buf[--len] = '\0';
        if (strcmp(buf, "up") == 0)
            e->up = 1;
        else if (strcmp(buf, "down") == 0)
            e->up = 0;
        else
            e->up = -1; /* "unknown" and anything else */
    } else {
        e->up = -1;
    }
    e->up_valid = 1;
    e->op_at = now;
    return e->up;
}

static void net_fill(net_stat_t *out, const net_prev_t *e, const net_prev_t *prev,
                     double now, int up)
{
    double dt = now - prev->t;

    memset(out, 0, sizeof *out);
    copy_str(out->name, sizeof out->name, e->name);
    out->rx_bytes = e->rx_bytes;
    out->tx_bytes = e->tx_bytes;
    out->rx_errs = e->rx_errs;
    out->tx_errs = e->tx_errs;
    out->rx_drop = e->rx_drop;
    out->tx_drop = e->tx_drop;
    out->up = up;

    if (!prev->have) {
        out->rx_bps = out->tx_bps = -1.0;
        out->rx_pps = out->tx_pps = -1.0;
        return;
    }
    if (dt <= 0.0) {
        out->rx_bps = out->tx_bps = 0.0;
        out->rx_pps = out->tx_pps = 0.0;
        return;
    }

    out->rx_bps = e->rx_bytes >= prev->rx_bytes
                      ? (double)(e->rx_bytes - prev->rx_bytes) / dt : 0.0;
    out->tx_bps = e->tx_bytes >= prev->tx_bytes
                      ? (double)(e->tx_bytes - prev->tx_bytes) / dt : 0.0;
    out->rx_pps = e->rx_packets >= prev->rx_packets
                      ? (double)(e->rx_packets - prev->rx_packets) / dt : 0.0;
    out->tx_pps = e->tx_packets >= prev->tx_packets
                      ? (double)(e->tx_packets - prev->tx_packets) / dt : 0.0;
}

static void net_refresh(sysstats_t *ss, double now)
{
    static char buf[NET_BUF_SIZE];
    char path[MTOP_PATH_MAX];
    char *line, *save = NULL;
    net_stat_t lo;
    int have_lo = 0;
    int i;

    ss->nnets = 0;
    for (i = 0; i < g_nnprev; i++)
        g_nprev[i].seen = 0;

    if (proc_path(path, sizeof path, "net/dev") != 0 ||
        slurp(path, buf, sizeof buf) < 0)
        return;

    for (line = strtok_r(buf, "\n", &save); line;
         line = strtok_r(NULL, "\n", &save)) {
        char *colon = strchr(line, ':');
        char name[64], *p;
        unsigned long long f[12];
        net_prev_t old, *e;
        int up;

        if (!colon)
            continue;
        *colon = '\0';
        p = line;
        while (*p == ' ' || *p == '\t')
            p++;
        copy_str(name, sizeof name, p);
        {
            size_t len = strlen(name);

            while (len > 0 && (name[len - 1] == ' ' || name[len - 1] == '\t'))
                name[--len] = '\0';
        }
        if (sscanf(colon + 1,
                   "%llu %llu %llu %llu %llu %llu %llu %llu"
                   " %llu %llu %llu %llu",
                   &f[0], &f[1], &f[2], &f[3], &f[4], &f[5], &f[6], &f[7],
                   &f[8], &f[9], &f[10], &f[11]) < 12)
            continue;

        e = net_prev_get(name);
        if (!e)
            break;
        old = *e;
        e->rx_bytes = f[0];
        e->rx_packets = f[1];
        e->rx_errs = f[2];
        e->rx_drop = f[3];
        e->tx_bytes = f[8];
        e->tx_packets = f[9];
        e->tx_errs = f[10];
        e->tx_drop = f[11];
        e->t = now;
        e->have = 1;
        up = net_operstate(e, now);

        if (ensure_nets(ss, ss->nnets + 1) != 0)
            break;
        if (strcmp(name, "lo") == 0) {
            net_fill(&lo, e, &old, now, up);
            have_lo = 1;
        } else {
            net_fill(&ss->nets[ss->nnets++], e, &old, now, up);
        }
    }

    /* "lo" always goes last, everything else keeps /proc/net/dev order. */
    if (have_lo && ensure_nets(ss, ss->nnets + 1) == 0)
        ss->nets[ss->nnets++] = lo;

    net_prev_prune();
}

/* ------------------------------------------------------------------ */
/* pressure stall information                                          */
/* ------------------------------------------------------------------ */

static void psi_read(psi_t *psi, const char *rel)
{
    char path[MTOP_PATH_MAX], buf[1024];
    char *line, *save = NULL;

    memset(psi, 0, sizeof *psi);
    if (proc_path(path, sizeof path, "pressure/%s", rel) != 0 ||
        slurp(path, buf, sizeof buf) < 0)
        return;

    for (line = strtok_r(buf, "\n", &save); line;
         line = strtok_r(NULL, "\n", &save)) {
        double a = 0.0, b = 0.0, c = 0.0;

        if (sscanf(line, "some avg10=%lf avg60=%lf avg300=%lf", &a, &b, &c) == 3) {
            psi->some10 = a;
            psi->some60 = b;
            psi->some300 = c;
            psi->have = 1;
        } else if (sscanf(line, "full avg10=%lf avg60=%lf avg300=%lf",
                          &a, &b, &c) == 3) {
            psi->full10 = a;
            psi->full60 = b;
            psi->full300 = c;
            psi->have = 1;
        }
    }
}

/* ------------------------------------------------------------------ */
/* temperatures                                                        */
/* ------------------------------------------------------------------ */

typedef struct {
    char chip[32];
    char label[48];
    char input[MTOP_PATH_MAX];
    double high, crit;
} temp_prev_t;

static temp_prev_t *g_tprev;
static int g_ntprev, g_captprev;
static double g_temp_disc_at = -1e9;
static double g_temp_read_at = -1e9;
static int g_temp_need_discover = 1;
static int g_temp_read_ok;

static void temp_read_attr(const char *dir, const char *prefix, const char *attr,
                           double *out)
{
    char path[MTOP_PATH_MAX];
    double v;

    *out = 0.0;
    if (fmt_path(path, sizeof path, "%s/%s%s", dir, prefix, attr) != 0)
        return;
    if (read_double_file(path, &v) == 0)
        *out = v / 1000.0;
}

static void temp_add(const char *dir, const char *file, const char *chip)
{
    char prefix[64], path[MTOP_PATH_MAX], val[128];
    temp_prev_t *t;

    if (sscanf(file, "%63[^_]_input", prefix) != 1)
        return;

    if (g_ntprev == g_captprev) {
        int cap = g_captprev ? g_captprev * 2 : 16;
        temp_prev_t *p = realloc(g_tprev, (size_t)cap * sizeof *p);

        if (!p)
            return;
        g_tprev = p;
        g_captprev = cap;
    }
    t = &g_tprev[g_ntprev];
    memset(t, 0, sizeof *t);
    copy_str(t->chip, sizeof t->chip, chip);
    if (fmt_path(t->input, sizeof t->input, "%s/%s", dir, file) != 0)
        return;

    if (fmt_path(path, sizeof path, "%s/%s_label", dir, prefix) == 0 &&
        slurp(path, val, sizeof val) >= 0) {
        size_t n = strlen(val);

        while (n > 0 && (val[n - 1] == '\n' || val[n - 1] == '\r'))
            val[--n] = '\0';
        copy_str(t->label, sizeof t->label, val);
    } else {
        copy_str(t->label, sizeof t->label, prefix);
    }

    /* tempN_max first (that is what sensors document as the high limit),
     * then tempN_high on chips that only expose the older name. */
    temp_read_attr(dir, prefix, "_max", &t->high);
    if (t->high == 0.0) {
        double v;

        temp_read_attr(dir, prefix, "_high", &v);
        if (v != 0.0)
            t->high = v;
    }
    temp_read_attr(dir, prefix, "_crit", &t->crit);
    g_ntprev++;
}

static int cmp_temp_prev(const void *a, const void *b)
{
    const temp_prev_t *x = a, *y = b;
    int r = strcmp(x->chip, y->chip);

    return r != 0 ? r : strcmp(x->label, y->label);
}

static void temp_discover(double now)
{
    char base[MTOP_PATH_MAX];
    DIR *hd;
    struct dirent *de;

    g_ntprev = 0;
    g_temp_disc_at = now;
    g_temp_need_discover = 0;

    if (sys_path(base, sizeof base, "class/hwmon") != 0)
        return;
    hd = opendir(base);
    if (!hd)
        return;

    while ((de = readdir(hd)) != NULL) {
        char dir[MTOP_PATH_MAX], path[MTOP_PATH_MAX], chip[32];
        DIR *sd;
        struct dirent *sf;

        if (strncmp(de->d_name, "hwmon", 5) != 0)
            continue;
        if (fmt_path(dir, sizeof dir, "%s/%s", base, de->d_name) != 0)
            continue;

        copy_str(chip, sizeof chip, de->d_name);
        if (fmt_path(path, sizeof path, "%s/name", dir) == 0 &&
            slurp(path, path, sizeof path) >= 0) {
            size_t n = strlen(path);

            while (n > 0 && (path[n - 1] == '\n' || path[n - 1] == '\r'))
                path[--n] = '\0';
            if (path[0])
                copy_str(chip, sizeof chip, path);
        }

        sd = opendir(dir);
        if (!sd)
            continue;
        while ((sf = readdir(sd)) != NULL) {
            size_t len = strlen(sf->d_name);

            if (strncmp(sf->d_name, "temp", 4) != 0 || len < 11 ||
                strcmp(sf->d_name + len - 6, "_input") != 0)
                continue;
            temp_add(dir, sf->d_name, chip);
        }
        closedir(sd);
    }
    closedir(hd);

    if (g_ntprev > 1)
        qsort(g_tprev, (size_t)g_ntprev, sizeof *g_tprev, cmp_temp_prev);
}

static int ensure_temps(sysstats_t *ss, int n)
{
    if (n <= g_cap_temps)
        return 0;
    if (n > 0) {
        int cap = g_cap_temps ? g_cap_temps : 8;
        temp_stat_t *p;

        while (cap < n)
            cap *= 2;
        p = realloc(ss->temps, (size_t)cap * sizeof *p);
        if (!p)
            return -1;
        ss->temps = p;
        g_cap_temps = cap;
    }
    return 0;
}

static void temp_refresh(sysstats_t *ss, double now)
{
    int i;
    int discover = g_temp_need_discover ||
                   now - g_temp_disc_at >= TEMP_REDISCOVER;

    if (discover)
        temp_discover(now);

    /*
     * Reading every hwmon input costs about 11 ms on a laptop (one sysfs
     * open+read per sensor), so it is done at most once every TEMP_PERIOD
     * seconds. In between, ss->temps still holds the values of the previous
     * read; a rediscovery forces an immediate read.
     */
    if (!discover && g_temp_read_ok && now - g_temp_read_at < TEMP_PERIOD)
        return;

    g_temp_read_at = now;
    g_temp_read_ok = 0;
    ss->ntemps = 0;
    for (i = 0; i < g_ntprev; i++) {
        const temp_prev_t *t = &g_tprev[i];
        char buf[64];
        char *end;
        double v;

        if (slurp(t->input, buf, sizeof buf) < 0) {
            /* The sensor vanished (or the read failed once): rescan on the
             * next refresh and drop it from this frame. */
            g_temp_need_discover = 1;
            continue;
        }
        v = strtod(buf, &end);
        if (end == buf)
            continue;
        if (ensure_temps(ss, ss->ntemps + 1) != 0)
            break;
        memset(&ss->temps[ss->ntemps], 0, sizeof *ss->temps);
        copy_str(ss->temps[ss->ntemps].chip, sizeof ss->temps[0].chip,
                 t->chip);
        copy_str(ss->temps[ss->ntemps].label, sizeof ss->temps[0].label,
                 t->label);
        ss->temps[ss->ntemps].celsius = v / 1000.0;
        ss->temps[ss->ntemps].high = t->high;
        ss->temps[ss->ntemps].crit = t->crit;
        ss->ntemps++;
    }
    /* Zero sensors is a valid result too: carry it until the next read. */
    g_temp_read_ok = 1;
}

/* ------------------------------------------------------------------ */
/* GPUs (/sys/class/drm/card*)                                         */
/* ------------------------------------------------------------------ */

typedef struct {
    char cur[192];              /* relative to the sysfs root            */
    char max[192];
} gpu_freq_path_t;

typedef struct {
    char card[16];              /* "card0"                               */
    char name[48];              /* product_name or "vendor:device"       */
    char driver[16];            /* "amdgpu", "i915", "xe"...            */
    char dir[96];               /* "class/drm/card0"                     */
    char dev[144];              /* "class/drm/card0/device"              */
    char hwmon[192];            /* "class/drm/card0/device/hwmon/hwmon2" */
    int num;                    /* card number, for a stable order       */
    int has_busy, has_vram, has_sclk;
    int has_temp, has_power_avg, has_power_in;
    gpu_freq_path_t freq[GPU_MAX_FREQ];
    int nfreq;
} gpu_prev_t;

static gpu_prev_t *g_gprev;
static int g_ngprev, g_capgprev;
static double g_gpu_disc_at = -1e9;
static int g_gpu_need_discover = 1;

static int rel_path_exists(const char *rel)
{
    char abs[MTOP_PATH_MAX];
    struct stat st;

    return sys_path(abs, sizeof abs, "%s", rel) == 0 &&
           stat(abs, &st) == 0;
}

static int rel_read_double(const char *rel, double *out)
{
    char abs[MTOP_PATH_MAX];

    return sys_path(abs, sizeof abs, "%s", rel) == 0 &&
           read_double_file(abs, out) == 0 ? 0 : -1;
}

static int rel_read_ull(const char *rel, unsigned long long *out)
{
    char abs[MTOP_PATH_MAX];

    return sys_path(abs, sizeof abs, "%s", rel) == 0 &&
           read_ull_file(abs, out) == 0 ? 0 : -1;
}

static void gpu_text(const char *rel, char *out, size_t cap)
{
    char abs[MTOP_PATH_MAX], buf[128];
    size_t n;

    out[0] = '\0';
    if (sys_path(abs, sizeof abs, "%s", rel) != 0 ||
        slurp(abs, buf, sizeof buf) < 0)
        return;
    n = strlen(buf);
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' ||
                     buf[n - 1] == ' ' || buf[n - 1] == '\t'))
        buf[--n] = '\0';
    copy_str(out, cap, buf);
}

static void gpu_link_base(const char *rel, char *out, size_t cap)
{
    char abs[MTOP_PATH_MAX], link[512];
    const char *base;
    ssize_t n;

    out[0] = '\0';
    if (sys_path(abs, sizeof abs, "%s", rel) != 0)
        return;
    n = readlink(abs, link, sizeof link - 1);
    if (n <= 0)
        return;
    link[n] = '\0';
    base = strrchr(link, '/');
    copy_str(out, cap, base ? base + 1 : link);
}

/* Strip a leading "0x"/"0X"; sysfs prints PCI ids that way. */
static void gpu_strip_hex(char *s)
{
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
        memmove(s, s + 2, strlen(s + 2) + 1);
}

static int gpu_card_num(const char *name)
{
    long v;
    char *end;

    if (strncmp(name, "card", 4) != 0 || !is_all_digits(name + 4))
        return -1;
    v = strtol(name + 4, &end, 10);
    if (*end || v < 0 || v > 9999)
        return -1;
    return (int)v;
}

static gpu_prev_t *gpu_prev_new(void)
{
    gpu_prev_t *p;

    if (g_ngprev == g_capgprev) {
        int cap = g_capgprev ? g_capgprev * 2 : 4;
        gpu_prev_t *np = realloc(g_gprev, (size_t)cap * sizeof *np);

        if (!np)
            return NULL;
        g_gprev = np;
        g_capgprev = cap;
    }
    p = &g_gprev[g_ngprev++];
    memset(p, 0, sizeof *p);
    return p;
}

static void gpu_add_freq(gpu_prev_t *g, const char *cur, const char *max)
{
    if (!cur || !*cur || g->nfreq >= GPU_MAX_FREQ || !rel_path_exists(cur))
        return;
    copy_str(g->freq[g->nfreq].cur, sizeof g->freq[0].cur, cur);
    g->freq[g->nfreq].max[0] = '\0';
    if (max && *max && rel_path_exists(max))
        copy_str(g->freq[g->nfreq].max, sizeof g->freq[0].max, max);
    g->nfreq++;
}

static void gpu_find_hwmon(gpu_prev_t *g)
{
    char hbase[192], abs[MTOP_PATH_MAX], rel[224], sub[256];
    DIR *d;
    struct dirent *de;

    if (fmt_path(hbase, sizeof hbase, "%s/hwmon", g->dev) != 0 ||
        sys_path(abs, sizeof abs, "%s", hbase) != 0)
        return;
    d = opendir(abs);
    if (!d)
        return;
    while ((de = readdir(d)) != NULL) {
        int any = 0;

        if (strncmp(de->d_name, "hwmon", 5) != 0)
            continue;
        if (fmt_path(rel, sizeof rel, "%s/%s", hbase, de->d_name) != 0)
            continue;
        if (fmt_path(sub, sizeof sub, "%s/temp1_input", rel) == 0 &&
            rel_path_exists(sub)) {
            g->has_temp = 1;
            any = 1;
        }
        if (fmt_path(sub, sizeof sub, "%s/power1_average", rel) == 0 &&
            rel_path_exists(sub)) {
            g->has_power_avg = 1;
            any = 1;
        } else if (fmt_path(sub, sizeof sub, "%s/power1_input", rel) == 0 &&
                   rel_path_exists(sub)) {
            g->has_power_in = 1;
            any = 1;
        }
        if (any) {
            copy_str(g->hwmon, sizeof g->hwmon, rel);
            break;
        }
    }
    closedir(d);
}

/* i915 and xe expose the frequency in several layouts depending on the
 * kernel generation; discovery keeps the files that exist. */
static void gpu_scan_freqs(gpu_prev_t *g)
{
    char rel[192], max[192], sub[192], abs[MTOP_PATH_MAX];
    int b;

    for (b = 0; b < 2; b++) {
        const char *base = b == 0 ? g->dir : g->dev;

        if (fmt_path(rel, sizeof rel, "%s/gt_cur_freq_mhz", base) == 0 &&
            fmt_path(max, sizeof max, "%s/gt_max_freq_mhz", base) == 0)
            gpu_add_freq(g, rel, max);
        if (fmt_path(sub, sizeof sub, "%s/gt", base) != 0 ||
            sys_path(abs, sizeof abs, "%s", sub) != 0)
            continue;
        {
            DIR *d = opendir(abs);
            struct dirent *de;

            if (!d)
                continue;
            while ((de = readdir(d)) != NULL) {
                if (strncmp(de->d_name, "gt", 2) != 0)
                    continue;
                if (fmt_path(rel, sizeof rel, "%s/%s/rps_cur_freq_mhz",
                             sub, de->d_name) == 0 &&
                    fmt_path(max, sizeof max, "%s/%s/rps_max_freq_mhz",
                             sub, de->d_name) == 0)
                    gpu_add_freq(g, rel, max);
            }
            closedir(d);
        }
    }

    /* xe: device/tileN/gtM/freq0/{cur_freq,max_freq} */
    if (sys_path(abs, sizeof abs, "%s", g->dev) != 0)
        return;
    {
        DIR *tiles = opendir(abs), *gts;
        struct dirent *te, *ge;

        if (!tiles)
            return;
        while ((te = readdir(tiles)) != NULL) {
            char tdir[192], tabs[MTOP_PATH_MAX];

            if (strncmp(te->d_name, "tile", 4) != 0)
                continue;
            if (fmt_path(tdir, sizeof tdir, "%s/%s", g->dev, te->d_name) != 0 ||
                sys_path(tabs, sizeof tabs, "%s", tdir) != 0)
                continue;
            gts = opendir(tabs);
            if (!gts)
                continue;
            while ((ge = readdir(gts)) != NULL) {
                if (strncmp(ge->d_name, "gt", 2) != 0)
                    continue;
                if (fmt_path(rel, sizeof rel, "%s/%s/freq0/cur_freq",
                             tdir, ge->d_name) == 0 &&
                    fmt_path(max, sizeof max, "%s/%s/freq0/max_freq",
                             tdir, ge->d_name) == 0)
                    gpu_add_freq(g, rel, max);
            }
            closedir(gts);
        }
        closedir(tiles);
    }
}

static int cmp_gpu_prev(const void *a, const void *b)
{
    const gpu_prev_t *x = a, *y = b;

    return x->num < y->num ? -1 : x->num > y->num ? 1 : 0;
}

static void gpu_discover(double now)
{
    char base[MTOP_PATH_MAX];
    DIR *d;
    struct dirent *de;

    g_ngprev = 0;
    g_gpu_disc_at = now;
    g_gpu_need_discover = 0;

    if (sys_path(base, sizeof base, "class/drm") != 0)
        return;
    d = opendir(base);
    if (!d)
        return;
    while ((de = readdir(d)) != NULL) {
        int num = gpu_card_num(de->d_name);
        char rel[192], vendor[32] = "", devid[32] = "";
        gpu_prev_t *g;

        if (num < 0)
            continue;
        g = gpu_prev_new();
        if (!g)
            break;
        g->num = num;
        copy_str(g->card, sizeof g->card, de->d_name);
        if (fmt_path(g->dir, sizeof g->dir, "class/drm/%s", de->d_name) != 0 ||
            fmt_path(g->dev, sizeof g->dev, "%s/device", g->dir) != 0) {
            g_ngprev--;
            continue;
        }
        /* Connectors (card0-DP-1) never reach here; a card without a
         * device directory is not a PCI/DRM card this code can name. */
        if (!rel_path_exists(g->dev)) {
            g_ngprev--;
            continue;
        }

        if (fmt_path(rel, sizeof rel, "%s/driver", g->dev) == 0)
            gpu_link_base(rel, g->driver, sizeof g->driver);

        if (fmt_path(rel, sizeof rel, "%s/product_name", g->dev) == 0)
            gpu_text(rel, g->name, sizeof g->name);
        if (!g->name[0]) {
            if (fmt_path(rel, sizeof rel, "%s/vendor", g->dev) == 0)
                gpu_text(rel, vendor, sizeof vendor);
            if (fmt_path(rel, sizeof rel, "%s/device", g->dev) == 0)
                gpu_text(rel, devid, sizeof devid);
            gpu_strip_hex(vendor);
            gpu_strip_hex(devid);
            if (vendor[0] && devid[0]) {
                char ids[96];

                snprintf(ids, sizeof ids, "%s:%s", vendor, devid);
                copy_str(g->name, sizeof g->name, ids);
            } else if (g->driver[0])
                copy_str(g->name, sizeof g->name, g->driver);
            else
                copy_str(g->name, sizeof g->name, g->card);
        }

        if (fmt_path(rel, sizeof rel, "%s/gpu_busy_percent", g->dev) == 0)
            g->has_busy = rel_path_exists(rel);
        {
            char used[192], total[192];

            if (fmt_path(used, sizeof used, "%s/mem_info_vram_used",
                         g->dev) == 0 &&
                fmt_path(total, sizeof total, "%s/mem_info_vram_total",
                         g->dev) == 0 &&
                rel_path_exists(used) && rel_path_exists(total))
                g->has_vram = 1;
        }
        if (fmt_path(rel, sizeof rel, "%s/pp_dpm_sclk", g->dev) == 0)
            g->has_sclk = rel_path_exists(rel);

        gpu_find_hwmon(g);
        gpu_scan_freqs(g);
    }
    closedir(d);

    if (g_ngprev > 1)
        qsort(g_gprev, (size_t)g_ngprev, sizeof *g_gprev, cmp_gpu_prev);
}

static int ensure_gpus(sysstats_t *ss, int n)
{
    if (n <= g_cap_gpus)
        return 0;
    if (n > 0) {
        int cap = g_cap_gpus ? g_cap_gpus : 4;
        gpu_stat_t *p;

        while (cap < n)
            cap *= 2;
        p = realloc(ss->gpus, (size_t)cap * sizeof *p);
        if (!p)
            return -1;
        ss->gpus = p;
        g_cap_gpus = cap;
    }
    return 0;
}

static void gpu_read_sclk(const char *rel, double *cur, double *max)
{
    char abs[MTOP_PATH_MAX], buf[4096];
    char *line, *save = NULL;

    if (sys_path(abs, sizeof abs, "%s", rel) != 0 ||
        slurp(abs, buf, sizeof buf) < 0)
        return;
    for (line = strtok_r(buf, "\n", &save); line;
         line = strtok_r(NULL, "\n", &save)) {
        char *colon = strchr(line, ':');
        char *end;
        double mhz;

        if (!colon)
            continue;
        mhz = strtod(colon + 1, &end);
        if (end == colon + 1)
            continue;
        if (strchr(line, '*'))
            *cur = mhz;
        if (mhz > *max)
            *max = mhz;
    }
}

static void gpu_refresh(sysstats_t *ss, double now)
{
    int i;

    ss->ngpus = 0;
    if (g_gpu_need_discover || now - g_gpu_disc_at >= GPU_REDISCOVER)
        gpu_discover(now);

    for (i = 0; i < g_ngprev; i++) {
        const gpu_prev_t *g = &g_gprev[i];
        char rel[224];
        gpu_stat_t *out;
        int k;

        if (ensure_gpus(ss, ss->ngpus + 1) != 0)
            break;
        out = &ss->gpus[ss->ngpus++];
        memset(out, 0, sizeof *out);
        copy_str(out->card, sizeof out->card, g->card);
        copy_str(out->name, sizeof out->name, g->name);
        copy_str(out->driver, sizeof out->driver, g->driver);
        out->busy = -1.0;
        out->vram_used = out->vram_total = 0;
        out->freq_mhz = out->freq_max_mhz = -1.0;
        out->temp = out->power_w = -1.0;

        if (g->has_busy &&
            fmt_path(rel, sizeof rel, "%s/gpu_busy_percent", g->dev) == 0)
            (void)rel_read_double(rel, &out->busy);
        if (g->has_vram) {
            if (fmt_path(rel, sizeof rel, "%s/mem_info_vram_used",
                         g->dev) == 0)
                (void)rel_read_ull(rel, &out->vram_used);
            if (fmt_path(rel, sizeof rel, "%s/mem_info_vram_total",
                         g->dev) == 0)
                (void)rel_read_ull(rel, &out->vram_total);
        }

        if (g->has_sclk &&
            fmt_path(rel, sizeof rel, "%s/pp_dpm_sclk", g->dev) == 0)
            gpu_read_sclk(rel, &out->freq_mhz, &out->freq_max_mhz);
        for (k = 0; k < g->nfreq; k++) {
            double cur, max;

            if (rel_read_double(g->freq[k].cur, &cur) == 0 &&
                cur > out->freq_mhz)
                out->freq_mhz = cur;
            if (g->freq[k].max[0] &&
                rel_read_double(g->freq[k].max, &max) == 0 &&
                max > out->freq_max_mhz)
                out->freq_max_mhz = max;
        }

        if (g->hwmon[0]) {
            if (g->has_temp &&
                fmt_path(rel, sizeof rel, "%s/temp1_input", g->hwmon) == 0) {
                double v;

                if (rel_read_double(rel, &v) == 0)
                    out->temp = v / 1000.0;
            }
            if (g->has_power_avg &&
                fmt_path(rel, sizeof rel, "%s/power1_average", g->hwmon) == 0) {
                double v;

                if (rel_read_double(rel, &v) == 0)
                    out->power_w = v / 1e6;
            } else if (g->has_power_in &&
                       fmt_path(rel, sizeof rel, "%s/power1_input",
                                g->hwmon) == 0) {
                double v;

                if (rel_read_double(rel, &v) == 0)
                    out->power_w = v / 1e6;
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* per-cgroup totals                                                   */
/* ------------------------------------------------------------------ */

static int *g_cghash;
static size_t g_cghashcap;
static int g_cghash_ok;

static size_t cg_hash(const char *s)
{
    unsigned long long h = 1469598103934665603ULL;

    while (*s) {
        h ^= (unsigned char)*s++;
        h *= 1099511628211ULL;
    }
    return (size_t)h;
}

static int cg_hash_prepare(size_t nprocs)
{
    size_t cap = 64;

    while (cap < nprocs * 2 + 1) {
        if (cap > ((size_t)-1) / 2)
            return -1;
        cap *= 2;
    }
    if (cap > g_cghashcap) {
        int *p = realloc(g_cghash, cap * sizeof *p);

        if (!p) {
            g_cghash_ok = 0;
            return -1;
        }
        g_cghash = p;
        g_cghashcap = cap;
    }
    memset(g_cghash, 0, g_cghashcap * sizeof *g_cghash);
    g_cghash_ok = 1;
    return 0;
}

static int ensure_cgroups(sysstats_t *ss, int n)
{
    if (n <= g_cap_cgroups)
        return 0;
    if (n > 0) {
        int cap = g_cap_cgroups ? g_cap_cgroups : 16;
        cg_stat_t *p;

        while (cap < n)
            cap *= 2;
        p = realloc(ss->cgroups, (size_t)cap * sizeof *p);
        if (!p)
            return -1;
        ss->cgroups = p;
        g_cap_cgroups = cap;
    }
    return 0;
}

static cg_stat_t *cg_entry(sysstats_t *ss, const char *name)
{
    size_t h, i;

    if (g_cghash_ok) {
        h = cg_hash(name) & (g_cghashcap - 1);
        for (i = 0; i < g_cghashcap; i++) {
            int slot = g_cghash[h];

            if (!slot) {
                int idx = ss->ncgroups;

                if (ensure_cgroups(ss, idx + 1) != 0)
                    return NULL;
                memset(&ss->cgroups[idx], 0, sizeof ss->cgroups[idx]);
                copy_str(ss->cgroups[idx].name, sizeof ss->cgroups[idx].name,
                         name);
                ss->ncgroups++;
                g_cghash[h] = idx + 1;
                return &ss->cgroups[idx];
            }
            if (strcmp(ss->cgroups[slot - 1].name, name) == 0)
                return &ss->cgroups[slot - 1];
            h = (h + 1) & (g_cghashcap - 1);
        }
        return NULL; /* table full: should not happen after prepare() */
    }

    for (i = 0; i < (size_t)ss->ncgroups; i++)
        if (strcmp(ss->cgroups[i].name, name) == 0)
            return &ss->cgroups[i];
    {
        int idx = ss->ncgroups;

        if (ensure_cgroups(ss, idx + 1) != 0)
            return NULL;
        memset(&ss->cgroups[idx], 0, sizeof ss->cgroups[idx]);
        copy_str(ss->cgroups[idx].name, sizeof ss->cgroups[idx].name,
                 name);
        ss->ncgroups++;
        return &ss->cgroups[idx];
    }
}

static int cmp_cg(const void *a, const void *b)
{
    const cg_stat_t *x = a, *y = b;

    if (x->cpu != y->cpu)
        return x->cpu > y->cpu ? -1 : 1;
    if (x->rss != y->rss)
        return x->rss > y->rss ? -1 : 1;
    return strcmp(x->name, y->name);
}

static void cgroups_refresh(sysstats_t *ss, const snapshot_t *s)
{
    size_t i;

    ss->ncgroups = 0;
    if (!s || s->nprocs == 0)
        return;
    if (cg_hash_prepare(s->nprocs) != 0) {
        /* The hash could not grow; fall back to a linear search. */
        g_cghash_ok = 0;
    }

    for (i = 0; i < s->nprocs; i++) {
        const proc_t *p = &s->procs[i];
        const char *name;
        cg_stat_t *cg;
        int leader;

        if (p->flags & PROC_F_KTHREAD)
            continue;
        /*
         * RSS and the process count belong to the thread group. In the
         * global thread view (PROC_NEED_THREADS) every row repeats the
         * process RSS, so only the leader adds it; %CPU is per thread and is
         * summed for every row. In the normal view tgid == pid.
         */
        leader = p->tgid == 0 || p->tgid == p->pid;
        name = cgroup_get(p->pid, p->starttime);
        if (!name || !*name)
            name = "(none)";
        cg = cg_entry(ss, name);
        if (!cg)
            break;
        if (p->pcpu > 0.0)
            cg->cpu += p->pcpu;
        if (leader) {
            cg->rss += p->rss;
            cg->nprocs++;
        }
    }

    /* Container rows show the container name when it is known. */
    for (i = 0; i < (size_t)ss->ncgroups; i++) {
        cg_stat_t *cg = &ss->cgroups[i];
        char kind[CONTAINER_KIND_MAX], id[CONTAINER_ID_MAX + 1];

        if (!container_parse_cgroup(cg->name, kind, sizeof kind, id,
                                    sizeof id))
            continue;
        if (strcmp(kind, "docker") != 0 && strcmp(kind, "podman") != 0)
            continue;
        {
            const char *name = container_name(id);

            if (name && *name)
                snprintf(cg->label, sizeof cg->label, "%s %s", kind, name);
        }
    }

    if (ss->ncgroups > 1)
        qsort(ss->cgroups, (size_t)ss->ncgroups, sizeof *ss->cgroups, cmp_cg);
}

/* ------------------------------------------------------------------ */
/* public entry points                                                 */
/* ------------------------------------------------------------------ */

static void reset_sources(void)
{
    free(g_dprev);
    g_dprev = NULL;
    g_ndprev = g_capdprev = 0;
    free(g_nprev);
    g_nprev = NULL;
    g_nnprev = g_capnprev = 0;
    free(g_tprev);
    g_tprev = NULL;
    g_ntprev = g_captprev = 0;
    g_temp_disc_at = -1e9;
    g_temp_read_at = -1e9;
    g_temp_need_discover = 1;
    g_temp_read_ok = 0;
    free(g_gprev);
    g_gprev = NULL;
    g_ngprev = g_capgprev = 0;
    g_gpu_disc_at = -1e9;
    g_gpu_need_discover = 1;
    free(g_cghash);
    g_cghash = NULL;
    g_cghashcap = 0;
    g_cghash_ok = 0;
}

void sysstats_init(sysstats_t *ss)
{
    memset(ss, 0, sizeof *ss);
    reset_sources();
    g_sys_root_dirty = 0;
}

void sysstats_free(sysstats_t *ss)
{
    free(ss->disks);
    free(ss->nets);
    free(ss->temps);
    free(ss->cgroups);
    free(ss->gpus);
    memset(ss, 0, sizeof *ss);
    g_cap_disks = g_cap_nets = g_cap_temps = g_cap_cgroups = g_cap_gpus = 0;
    reset_sources();
}

void sysstats_refresh(sysstats_t *ss, const snapshot_t *s, unsigned need,
                      double now)
{
    if (g_sys_root_dirty) {
        reset_sources();
        g_sys_root_dirty = 0;
    }

    need &= SYS_NEED_MASK;
    if (need & SYS_NEED_DISK)
        disk_refresh(ss, now);
    if (need & SYS_NEED_NET)
        net_refresh(ss, now);
    if (need & SYS_NEED_PSI) {
        psi_read(&ss->psi_cpu, "cpu");
        psi_read(&ss->psi_mem, "memory");
        psi_read(&ss->psi_io, "io");
    }
    if (need & SYS_NEED_TEMP)
        temp_refresh(ss, now);
    if (need & SYS_NEED_GPU)
        gpu_refresh(ss, now);
    if (need & SYS_NEED_CGROUPS)
        cgroups_refresh(ss, s);
}
