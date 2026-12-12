/*
 * test_sysstats.c - unit tests for the phase 6 data side: disk and network
 * deltas (including resets), whole-disk filtering, "lo" ordering, PSI,
 * hwmon discovery/labels, cgroup sums and the history rings.
 *
 * The fixture tree is copied to a temporary directory because the tests
 * rewrite /proc files between refreshes.
 */
#define _GNU_SOURCE

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "procinfo.h"
#include "snapshot.h"
#include "sysstats.h"
#include "util.h"

static int g_checks;
static int g_failures;

static void check(int cond, const char *name)
{
    g_checks++;
    if (cond) {
        printf("ok   %s\n", name);
    } else {
        printf("FAIL %s\n", name);
        g_failures++;
    }
}

static int near(double a, double b, double eps)
{
    return fabs(a - b) <= eps;
}

static int write_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");

    if (!f)
        return -1;
    if (fputs(text, f) == EOF) {
        fclose(f);
        return -1;
    }
    return fclose(f) == 0 ? 0 : -1;
}

static void join(char *out, size_t cap, const char *dir, const char *name)
{
    snprintf(out, cap, "%s/%s", dir, name);
}

static const disk_stat_t *find_disk(const sysstats_t *ss, const char *name)
{
    int i;

    for (i = 0; i < ss->ndisks; i++)
        if (strcmp(ss->disks[i].name, name) == 0)
            return &ss->disks[i];
    return NULL;
}

static const net_stat_t *find_net(const sysstats_t *ss, const char *name)
{
    int i;

    for (i = 0; i < ss->nnets; i++)
        if (strcmp(ss->nets[i].name, name) == 0)
            return &ss->nets[i];
    return NULL;
}

static const cg_stat_t *find_cg(const sysstats_t *ss, const char *name)
{
    int i;

    for (i = 0; i < ss->ncgroups; i++)
        if (strcmp(ss->cgroups[i].name, name) == 0)
            return &ss->cgroups[i];
    return NULL;
}

static const gpu_stat_t *find_gpu(const sysstats_t *ss, const char *card)
{
    int i;

    for (i = 0; i < ss->ngpus; i++)
        if (strcmp(ss->gpus[i].card, card) == 0)
            return &ss->gpus[i];
    return NULL;
}

static void test_disks(sysstats_t *ss, const char *proc)
{
    char path[512];
    const disk_stat_t *d;

    join(path, sizeof path, proc, "diskstats");

    sysstats_refresh(ss, NULL, SYS_NEED_DISK, 100.0);
    check(ss->ndisks == 3, "disk: only whole disks kept");
    check(ss->ndisks > 0 && strcmp(ss->disks[0].name, "sda") == 0,
          "disk: file order kept (sda first)");
    check(find_disk(ss, "sda1") == NULL, "disk: partition dropped");
    check(find_disk(ss, "loop0") == NULL, "disk: loop dropped");
    check(find_disk(ss, "ram0") == NULL, "disk: ram dropped");
    d = find_disk(ss, "sdb");
    check(d != NULL && d->rd_bytes == 0 && d->rd_bps == -1.0,
          "disk: zero-I/O whole disk kept with first rates -1");
    d = find_disk(ss, "sda");
    check(d != NULL && d->rd_bytes == 20000ULL * 512 &&
          near(d->rd_bps, -1.0, 0.001), "disk: totals and first rate");
    check(d != NULL && near(d->util, 0.0, 0.001), "disk: first util is 0");

    if (write_file(path,
                   "   8       0 sda 1020 0 22000 100 510 0 12000 50 0 1500 80\n"
                   "   8       1 sda1 800 0 16000 80 400 0 8000 40 0 400 60\n"
                   "   7       0 loop0 10 0 100 1 5 0 50 1 0 5 2\n"
                   "   1       0 ram0 0 0 0 0 0 0 0 0 0 0 0\n"
                   "   8      16 sdb 0 0 0 0 0 0 0 0 0 0 0\n"
                   " 259       0 nvme0n1 2000 0 400000 200 1000 0 200000 100 0 300 50\n")
        != 0)
        return;
    sysstats_refresh(ss, NULL, SYS_NEED_DISK, 102.0);
    d = find_disk(ss, "sda");
    check(d != NULL && near(d->rd_bps, 512000.0, 0.5) &&
          near(d->wr_bps, 512000.0, 0.5), "disk: sector rates per second");
    check(d != NULL && near(d->rd_iops, 10.0, 0.001) &&
          near(d->wr_iops, 5.0, 0.001), "disk: IOPS");
    check(d != NULL && near(d->util, 50.0, 0.001),
          "disk: util from io_ticks and elapsed time");

    if (write_file(path,
                   "   8       0 sda 5 0 100 10 2 0 50 5 0 10 5\n"
                   "   8      16 sdb 0 0 0 0 0 0 0 0 0 0 0\n"
                   " 259       0 nvme0n1 2000 0 400000 200 1000 0 200000 100 0 300 50\n")
        != 0)
        return;
    sysstats_refresh(ss, NULL, SYS_NEED_DISK, 104.0);
    d = find_disk(ss, "sda");
    check(d != NULL && near(d->rd_bps, 0.0, 0.001) &&
          near(d->wr_bps, 0.0, 0.001) && near(d->util, 0.0, 0.001),
          "disk: decreasing counters mean a reset, rates 0");

    if (write_file(path,
                   "   8       0 sda 10 0 200 10 3 0 60 5 0 20 5\n"
                   "   8      16 sdb 0 0 0 0 0 0 0 0 0 0 0\n")
        != 0)
        return;
    sysstats_refresh(ss, NULL, SYS_NEED_DISK, 106.0);
    check(ss->ndisks == 2 && find_disk(ss, "nvme0n1") == NULL,
          "disk: disappeared device removed");

    if (write_file(path,
                   "   8       0 sda 20 0 300 10 4 0 70 5 0 30 5\n"
                   "   8      16 sdb 0 0 0 0 0 0 0 0 0 0 0\n"
                   " 259       0 nvme0n1 2000 0 400000 200 1000 0 200000 100 0 300 50\n")
        != 0)
        return;
    sysstats_refresh(ss, NULL, SYS_NEED_DISK, 108.0);
    d = find_disk(ss, "nvme0n1");
    check(d != NULL && near(d->rd_bps, -1.0, 0.001),
          "disk: replugged device starts again with rates -1");
}

static void test_nets(sysstats_t *ss, const char *proc, const char *sysdir)
{
    char path[512], state[512];
    const net_stat_t *n;

    join(path, sizeof path, proc, "net/dev");
    join(state, sizeof state, sysdir, "class/net/eth0/operstate");

    sysstats_refresh(ss, NULL, SYS_NEED_NET, 100.0);
    check(ss->nnets == 3, "net: all interfaces parsed");
    check(ss->nnets > 0 && strcmp(ss->nets[0].name, "wlan0") == 0 &&
          strcmp(ss->nets[1].name, "eth0") == 0 &&
          strcmp(ss->nets[2].name, "lo") == 0,
          "net: file order kept and lo last");
    n = find_net(ss, "eth0");
    check(n != NULL && near(n->rx_bps, -1.0, 0.001),
          "net: first rates are -1");
    check(n != NULL && n->up == 1, "net: eth0 operstate up");
    n = find_net(ss, "wlan0");
    check(n != NULL && n->up == 0, "net: wlan0 operstate down");
    n = find_net(ss, "lo");
    check(n != NULL && n->up == -1, "net: unknown operstate is -1");

    if (write_file(path,
                   "Inter-|   Receive                                                |  Transmit\n"
                   " face |bytes    packets errs drop fifo frame compressed multicast|bytes    packets errs drop fifo colls carrier compressed\n"
                   " wlan0: 102000 1100 1 2 0 0 0 0 200000 2000 3 4 0 0 0 0\n"
                   "    lo: 5000 50 0 0 0 0 0 0 5000 50 0 0 0 0 0 0\n"
                   "  eth0: 2004000 20040 0 0 0 0 0 0 3000000 30000 0 0 0 0 0 0\n")
        != 0)
        return;
    write_file(state, "down\n");
    sysstats_refresh(ss, NULL, SYS_NEED_NET, 101.0);
    n = find_net(ss, "wlan0");
    check(n != NULL && near(n->rx_bps, 2000.0, 0.001) &&
          near(n->rx_pps, 100.0, 0.001), "net: byte and packet rates");
    n = find_net(ss, "eth0");
    check(n != NULL && near(n->rx_bps, 4000.0, 0.001),
          "net: second interface rates");
    check(n != NULL && n->up == 1, "net: operstate cached for a few seconds");

    sysstats_refresh(ss, NULL, SYS_NEED_NET, 110.0);
    n = find_net(ss, "eth0");
    check(n != NULL && n->up == 0, "net: operstate re-read after the cache");

    if (write_file(path,
                   " wlan0: 10 1 0 0 0 0 0 0 10 1 0 0 0 0 0 0\n"
                   "    lo: 5000 50 0 0 0 0 0 0 5000 50 0 0 0 0 0 0\n"
                   "  eth0: 1 1 0 0 0 0 0 0 1 1 0 0 0 0 0 0\n")
        != 0)
        return;
    sysstats_refresh(ss, NULL, SYS_NEED_NET, 111.0);
    n = find_net(ss, "wlan0");
    check(n != NULL && near(n->rx_bps, 0.0, 0.001) &&
          near(n->rx_pps, 0.0, 0.001),
          "net: decreasing counters mean a reset, rates 0");
}

static void test_psi(sysstats_t *ss, const char *proc)
{
    char path[512];

    sysstats_refresh(ss, NULL, SYS_NEED_PSI, 100.0);
    check(ss->psi_cpu.have && near(ss->psi_cpu.some10, 1.25, 0.001),
          "psi: cpu some avg10");
    check(ss->psi_mem.have && near(ss->psi_mem.some60, 1.50, 0.001) &&
          near(ss->psi_mem.full10, 1.00, 0.001), "psi: memory some/full");
    check(ss->psi_io.have && near(ss->psi_io.some300, 1.25, 0.001),
          "psi: io some avg300");

    join(path, sizeof path, proc, "pressure/cpu");
    unlink(path);
    join(path, sizeof path, proc, "pressure/memory");
    unlink(path);
    join(path, sizeof path, proc, "pressure/io");
    unlink(path);
    sysstats_refresh(ss, NULL, SYS_NEED_PSI, 101.0);
    check(!ss->psi_cpu.have && !ss->psi_mem.have && !ss->psi_io.have,
          "psi: missing files mean have = 0");
}

static void test_temps(sysstats_t *ss, const char *sysdir)
{
    char path[512];

    sysstats_refresh(ss, NULL, SYS_NEED_TEMP, 100.0);
    check(ss->ntemps == 3, "temp: three sensors discovered");
    check(ss->ntemps == 3 && strcmp(ss->temps[0].chip, "coretemp") == 0 &&
          strcmp(ss->temps[0].label, "Core 0") == 0,
          "temp: sorted by chip then label");
    check(ss->ntemps == 3 && near(ss->temps[0].celsius, 41.0, 0.001) &&
          near(ss->temps[0].crit, 95.0, 0.001) &&
          near(ss->temps[0].high, 0.0, 0.001), "temp: crit and missing max");
    check(ss->ntemps == 3 &&
          strcmp(ss->temps[1].label, "Package id 0") == 0 &&
          near(ss->temps[1].celsius, 45.0, 0.001) &&
          near(ss->temps[1].high, 100.0, 0.001), "temp: label and max");
    check(ss->ntemps == 3 && strcmp(ss->temps[2].chip, "k10temp") == 0 &&
          strcmp(ss->temps[2].label, "temp1") == 0 &&
          near(ss->temps[2].high, 70.0, 0.001) &&
          near(ss->temps[2].crit, 85.0, 0.001),
          "temp: label fallback and high fallback");

    join(path, sizeof path, sysdir, "class/hwmon/hwmon0/temp2_input");
    write_file(path, "55000\n");
    sysstats_refresh(ss, NULL, SYS_NEED_TEMP, 101.0);
    check(ss->ntemps == 3 && near(ss->temps[0].celsius, 41.0, 0.001),
          "temp: reads are throttled for 2 s (previous values kept)");
    sysstats_refresh(ss, NULL, SYS_NEED_TEMP, 102.5);
    check(ss->ntemps == 3 && near(ss->temps[0].celsius, 55.0, 0.001),
          "temp: only input is re-read after the throttle period");

    join(path, sizeof path, sysdir, "class/hwmon/hwmon1/temp1_input");
    unlink(path);
    sysstats_refresh(ss, NULL, SYS_NEED_TEMP, 104.5);
    check(ss->ntemps == 2 && strcmp(ss->temps[0].chip, "coretemp") == 0,
          "temp: unreadable sensor skipped");
    sysstats_refresh(ss, NULL, SYS_NEED_TEMP, 105.0);
    check(ss->ntemps == 2, "temp: failed read triggers a rediscovery");
}

static void test_gpus(sysstats_t *ss, const char *sysdir)
{
    char path[512];
    const gpu_stat_t *g;

    sysstats_refresh(ss, NULL, SYS_NEED_GPU, 100.0);
    check(ss->ngpus == 2, "gpu: cards found, connector ignored");
    check(ss->ngpus == 2 && strcmp(ss->gpus[0].card, "card0") == 0 &&
          strcmp(ss->gpus[1].card, "card1") == 0,
          "gpu: card order");
    g = find_gpu(ss, "card0");
    check(g != NULL && strcmp(g->driver, "amdgpu") == 0 &&
          strcmp(g->name, "1002:73bf") == 0,
          "gpu: amdgpu driver and vendor:device fallback");
    check(g != NULL && near(g->busy, 37.0, 0.001) &&
          g->vram_used == 1073741824ULL &&
          g->vram_total == 4294967296ULL, "gpu: amdgpu busy and VRAM");
    check(g != NULL && near(g->freq_mhz, 700.0, 0.001) &&
          near(g->freq_max_mhz, 2000.0, 0.001),
          "gpu: amdgpu sclk active line and maximum");
    check(g != NULL && near(g->temp, 58.0, 0.001) &&
          near(g->power_w, 14.5, 0.001),
          "gpu: hwmon temperature and power1_average");
    g = find_gpu(ss, "card1");
    check(g != NULL && strcmp(g->driver, "i915") == 0 &&
          strcmp(g->name, "Intel Iris Xe Graphics") == 0,
          "gpu: i915 product_name");
    check(g != NULL && near(g->busy, -1.0, 0.001) &&
          g->vram_used == 0 && g->vram_total == 0,
          "gpu: i915 has no busy/VRAM figures");
    check(g != NULL && near(g->freq_mhz, 350.0, 0.001) &&
          near(g->freq_max_mhz, 1200.0, 0.001),
          "gpu: i915 gt frequency");
    check(g != NULL && near(g->temp, 45.0, 0.001) &&
          near(g->power_w, -1.0, 0.001),
          "gpu: i915 temperature, power unknown");

    join(path, sizeof path, sysdir, "class/drm/card0/device/gpu_busy_percent");
    write_file(path, "55\n");
    join(path, sizeof path, sysdir, "class/drm/card0/device/pp_dpm_sclk");
    write_file(path, "0: 200Mhz \n1: 500Mhz \n2: 2000Mhz *\n");
    sysstats_refresh(ss, NULL, SYS_NEED_GPU, 101.0);
    g = find_gpu(ss, "card0");
    check(g != NULL && near(g->busy, 55.0, 0.001) &&
          near(g->freq_mhz, 2000.0, 0.001),
          "gpu: values re-read every refresh");
}

static void test_cgroups(sysstats_t *ss, const char *proc)
{
    proc_t procs[6];
    snapshot_t snap;

    proc_root_set(proc);
    cgroup_free();
    memset(&snap, 0, sizeof snap);
    memset(procs, 0, sizeof procs);

    procs[0].pid = 10; procs[0].pcpu = 20.0; procs[0].rss = 1000;
    procs[1].pid = 11; procs[1].pcpu = 5.0;  procs[1].rss = 3000;
    procs[2].pid = 12; procs[2].pcpu = 10.0; procs[2].rss = 2000;
    procs[3].pid = 13; procs[3].pcpu = 50.0; procs[3].rss = 999999;
    procs[3].flags = PROC_F_KTHREAD;
    procs[4].pid = 14; procs[4].pcpu = 1.0;  procs[4].rss = 500;
    /* A non-leader thread: its %CPU counts, its process RSS does not. */
    procs[5].pid = 15; procs[5].tgid = 10; procs[5].pcpu = 7.0;
    procs[5].rss = 9999;
    snap.procs = procs;
    snap.nprocs = 6;

    sysstats_refresh(ss, &snap, SYS_NEED_CGROUPS, 200.0);
    check(ss->ncgroups == 3, "cgroup: kernel thread skipped, groups merged");
    check(ss->ncgroups == 3 &&
          strcmp(ss->cgroups[0].name, "system.slice/foo.service") == 0 &&
          near(ss->cgroups[0].cpu, 32.0, 0.001) &&
          ss->cgroups[0].rss == 4000 && ss->cgroups[0].nprocs == 2,
          "cgroup: cpu/rss/count summed per group");
    check(find_cg(ss, "system.slice/bar.service") == NULL,
          "cgroup: kernel thread's group does not appear");
    check(ss->ncgroups == 3 &&
          strcmp(ss->cgroups[1].name,
                 "user-1000.slice/session-1.scope") == 0 &&
          near(ss->cgroups[1].cpu, 10.0, 0.001), "cgroup: sorted by cpu");
    check(ss->ncgroups == 3 && strcmp(ss->cgroups[2].name, "(none)") == 0 &&
          ss->cgroups[2].nprocs == 1, "cgroup: empty name becomes (none)");
}

/* Containers without permissions: no diskstats, net, pressure, hwmon or
 * cgroup files. Every source must report "unavailable" and nothing crashes. */
static void test_unavailable(sysstats_t *ss, const char *proc, const char *sysdir)
{
    char path[512], missing[1024];
    snapshot_t empty;

    join(path, sizeof path, proc, "diskstats");
    unlink(path);
    join(path, sizeof path, proc, "net/dev");
    unlink(path);
    join(path, sizeof path, proc, "pressure/cpu");
    unlink(path);
    join(path, sizeof path, proc, "pressure/memory");
    unlink(path);
    join(path, sizeof path, proc, "pressure/io");
    unlink(path);

    snprintf(missing, sizeof missing, "%s/container-without-sysfs", sysdir);
    sys_root_set(missing);
    proc_root_set(proc);
    memset(&empty, 0, sizeof empty);

    sysstats_refresh(ss, &empty,
                     SYS_NEED_DISK | SYS_NEED_NET | SYS_NEED_PSI |
                     SYS_NEED_TEMP | SYS_NEED_GPU | SYS_NEED_CGROUPS, 300.0);
    check(ss->ndisks == 0, "unavailable: no diskstats means no disks");
    check(ss->nnets == 0, "unavailable: no net/dev means no interfaces");
    check(!ss->psi_cpu.have && !ss->psi_mem.have && !ss->psi_io.have,
          "unavailable: no pressure files means have = 0");
    check(ss->ntemps == 0, "unavailable: no hwmon means no sensors");
    check(ss->ngpus == 0, "unavailable: no DRM class means no GPUs");
    check(ss->ncgroups == 0, "unavailable: no snapshot means no cgroups");
}

static void test_hist(void)
{
    snapshot_t s;
    sysstats_t ss;
    net_stat_t nets[2];
    temp_stat_t temps[1];
    gpu_stat_t gpus[2];
    int id, i;

    hist_free();
    memset(&s, 0, sizeof s);
    memset(&ss, 0, sizeof ss);
    memset(nets, 0, sizeof nets);
    memset(temps, 0, sizeof temps);
    memset(gpus, 0, sizeof gpus);

    id = hist_find("cpu");
    check(id >= 0 && hist_find("nope") == -1, "hist: find known/unknown");
    check(hist_metrics() == 13, "hist: thirteen metrics");
    check(hist_find("gpu") >= 0 &&
          strcmp(hist_unit(hist_find("gpu")), "%") == 0,
          "hist: gpu metric and unit");
    check(strcmp(hist_name(id), "cpu") == 0 &&
          strcmp(hist_unit(hist_find("disk.rd")), "B/s") == 0,
          "hist: names and units");

    hist_enable(id);
    hist_enable(id); /* two panels on the same metric */
    hist_enable(hist_find("net.rx"));
    hist_enable(hist_find("temp"));
    check(hist_needs() == (SYS_NEED_NET | SYS_NEED_TEMP),
          "hist: needs only the sources the enabled metrics use");
    hist_enable(hist_find("disk.wr"));
    hist_enable(hist_find("psi.io"));
    check((hist_needs() & (SYS_NEED_DISK | SYS_NEED_PSI)) ==
          (SYS_NEED_DISK | SYS_NEED_PSI), "hist: disk and PSI needs");
    hist_disable(hist_find("disk.wr"));
    hist_disable(hist_find("psi.io"));
    hist_enable(hist_find("gpu"));
    check((hist_needs() & SYS_NEED_GPU) == SYS_NEED_GPU,
          "hist: gpu metric asks for the GPU source");

    nets[0].name[0] = 'e'; nets[0].name[1] = 't'; nets[0].name[2] = 'h';
    nets[0].name[3] = '0'; nets[0].name[4] = '\0';
    nets[0].rx_bps = -1.0;
    temps[0].celsius = 42.0;
    gpus[0].busy = 11.0;
    gpus[1].busy = 42.0;
    ss.nets = nets;
    ss.nnets = 1;
    ss.temps = temps;
    ss.ntemps = 1;
    ss.gpus = gpus;
    ss.ngpus = 2;
    s.cpu_pct[0] = 10.0;
    s.mem.total = 100;

    hist_push(&s, &ss);
    check(hist_count(id) == 1, "hist: cpu sample recorded on first frame");
    check(hist_count(hist_find("net.rx")) == 0,
          "hist: first net rate (-1) is skipped, not recorded");
    check(hist_count(hist_find("temp")) == 1, "hist: temp sample recorded");
    check(hist_count(hist_find("gpu")) == 1 &&
          near(hist_value(hist_find("gpu"), 0), 42.0, 0.001),
          "hist: gpu records the busiest card");

    for (i = 0; i < HIST_LEN + 5; i++) {
        s.cpu_pct[0] = 10.0 + (double)i * 0.1;
        nets[0].rx_bps = 100.0 + i;
        temps[0].celsius = 43.0 + i;
        hist_push(&s, &ss);
    }

    check(hist_count(id) == HIST_LEN, "hist: ring caps at HIST_LEN");
    check(near(hist_value(id, 0), 10.5, 0.001),
          "hist: oldest cpu value after wrap");
    check(near(hist_value(id, HIST_LEN - 1),
               10.0 + (double)(HIST_LEN + 4) * 0.1, 0.001),
          "hist: newest cpu value after wrap");
    check(hist_count(hist_find("net.rx")) == HIST_LEN &&
          near(hist_value(hist_find("net.rx"), 0), 105.0, 0.001) &&
          near(hist_value(hist_find("net.rx"), HIST_LEN - 1),
               100.0 + HIST_LEN + 4, 0.001), "hist: net ring skips only the first");
    check(near(hist_value(hist_find("temp"), HIST_LEN - 1),
               43.0 + HIST_LEN + 4, 0.001), "hist: temp tracks the hottest sensor");
    check(hist_count(hist_find("gpu")) == HIST_LEN &&
          near(hist_value(hist_find("gpu"), HIST_LEN - 1), 42.0, 0.001),
          "hist: gpu remains the busiest card");

    hist_disable(hist_find("gpu"));
    hist_disable(id);
    check(hist_count(id) == HIST_LEN, "hist: one disable keeps the metric");
    hist_disable(id);
    check(hist_count(id) == 0, "hist: last disable frees the metric");

    hist_disable(hist_find("net.rx"));
    hist_disable(hist_find("temp"));
    check(hist_needs() == 0, "hist: no needs after disabling everything");
    hist_free();
}

int main(void)
{
    char tmp[] = "/tmp/mtop-sysstats-XXXXXX";
    char fixture[512], cmd[1200], proc[512], sysdir[512], home[512];
    sysstats_t ss;

    if (!mkdtemp(tmp)) {
        perror("mkdtemp");
        return 1;
    }
    snprintf(fixture, sizeof fixture, "%s", "tests/fixtures/sysdata");
    snprintf(cmd, sizeof cmd, "cp -R '%s/.' '%s/'", fixture, tmp);
    if (system(cmd) != 0) {
        fprintf(stderr, "could not copy the fixture tree\n");
        return 1;
    }
    snprintf(proc, sizeof proc, "%s/proc", tmp);
    snprintf(sysdir, sizeof sysdir, "%s/sys", tmp);
    snprintf(home, sizeof home, "%s/cgproc", tmp);

    proc_root_set(proc);
    sys_root_set(sysdir);
    sysconst_init();
    sysstats_init(&ss);

    test_disks(&ss, proc);
    test_nets(&ss, proc, sysdir);
    test_psi(&ss, proc);
    test_temps(&ss, sysdir);
    test_gpus(&ss, sysdir);
    test_cgroups(&ss, home);
    test_hist();
    test_unavailable(&ss, proc, sysdir);

    sysstats_free(&ss);
    hist_free();
    cgroup_free();
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", tmp);
    if (system(cmd) != 0) { /* best effort */ }

    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
