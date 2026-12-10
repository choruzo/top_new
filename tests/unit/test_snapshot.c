/*
 * test_snapshot.c - phase 8 /proc restrictions: hidepid mount options in
 * "mounts" or "self/mountinfo", a container where /proc/stat and
 * /proc/meminfo cannot be read (zeros, no crash), and the EACCES/EPERM
 * process counter (snapshot_t.ndenied).
 */
#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "snapshot.h"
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

static void put(const char *root, const char *rel, const char *data)
{
    char path[512];
    FILE *f;

    snprintf(path, sizeof path, "%s/%s", root, rel);
    f = fopen(path, "w");
    if (!f) {
        perror(path);
        exit(1);
    }
    fputs(data, f);
    fclose(f);
}

static void copy(const char *root, const char *rel, const char *from)
{
    char buf[8192];
    ssize_t n = slurp(from, buf, sizeof buf);

    if (n < 0) {
        perror(from);
        exit(1);
    }
    buf[n] = '\0';
    put(root, rel, buf);
}

static void mkdir_in(const char *root, const char *rel)
{
    char path[512];

    snprintf(path, sizeof path, "%s/%s", root, rel);
    if (mkdir(path, 0700) != 0) {
        perror(path);
        exit(1);
    }
}

static void base_proc(const char *root)
{
    mkdir_in(root, "10");
    mkdir_in(root, "11");
    copy(root, "stat", "tests/fixtures/basic/stat");
    copy(root, "meminfo", "tests/fixtures/basic/meminfo");
    copy(root, "loadavg", "tests/fixtures/basic/loadavg");
    copy(root, "uptime", "tests/fixtures/basic/uptime");
    copy(root, "10/stat", "tests/fixtures/basic/1/stat");
    copy(root, "10/statm", "tests/fixtures/basic/1/statm");
    copy(root, "10/status", "tests/fixtures/basic/1/status");
    copy(root, "11/stat", "tests/fixtures/basic/3/stat");
    copy(root, "11/statm", "tests/fixtures/basic/3/statm");
    copy(root, "11/status", "tests/fixtures/basic/3/status");
}

static void refresh(snapshot_t *s, unsigned need)
{
    snapshot_init(s);
    snapshot_refresh_ex(s, 'N', need);
}

int main(void)
{
    char root[] = "/tmp/mtop-snap-XXXXXX";
    char root2[] = "/tmp/mtop-snap2-XXXXXX";
    char root3[] = "/tmp/mtop-snap3-XXXXXX";
    char path[512], cmd[600];
    snapshot_t s;

    if (!mkdtemp(root) || !mkdtemp(root2) || !mkdtemp(root3)) {
        perror("mkdtemp");
        return 1;
    }

    /* --- a /proc mounted with hidepid=2, listed in mounts ------------ */
    base_proc(root);
    put(root, "mounts",
        "sysfs /sys sysfs rw,nosuid,nodev,noexec,relatime 0 0\n"
        "proc /proc proc rw,nosuid,nodev,noexec,relatime,hidepid=2 0 0\n");
    proc_root_set(root);
    sysconst_init();
    refresh(&s, PROC_NEED_SHR);
    check((s.restricted & SNAP_RESTRICT_HIDEPID) != 0,
          "snapshot: hidepid=2 in mounts sets HIDEPID");
    check((s.restricted & SNAP_RESTRICT_NOSTAT) == 0,
          "snapshot: readable stat/meminfo does not set NOSTAT");
    check(s.nprocs == 2 && s.ndenied == 0,
          "snapshot: the visible processes are collected normally");
    snapshot_free(&s);

    /* hidepid=0 must not set the bit. */
    put(root, "mounts",
        "proc /proc proc rw,relatime,hidepid=0 0 0\n");
    refresh(&s, PROC_NEED_SHR);
    check((s.restricted & SNAP_RESTRICT_HIDEPID) == 0,
          "snapshot: hidepid=0 is a full view");
    snapshot_free(&s);

    /* --- and in self/mountinfo, with hidepid=invisible --------------- */
    snprintf(path, sizeof path, "%s/mounts", root);
    unlink(path);               /* mountinfo is checked first, but remove it */
    mkdir_in(root, "self");
    put(root, "self/mountinfo",
        "36 1 0:32 / /proc rw,nosuid,nodev,noexec,relatime - proc proc "
        "rw,hidepid=invisible\n");
    refresh(&s, PROC_NEED_SHR);
    check((s.restricted & SNAP_RESTRICT_HIDEPID) != 0,
          "snapshot: hidepid=invisible in mountinfo sets HIDEPID");
    snapshot_free(&s);

    /* --- a container without readable /proc/stat or /proc/meminfo ---- */
    mkdir_in(root2, "42");
    copy(root2, "42/stat", "tests/fixtures/basic/1/stat");
    copy(root2, "42/statm", "tests/fixtures/basic/1/statm");
    copy(root2, "42/status", "tests/fixtures/basic/1/status");
    proc_root_set(root2);
    refresh(&s, 0);
    check((s.restricted & SNAP_RESTRICT_NOSTAT) != 0,
          "snapshot: missing stat/meminfo sets NOSTAT");
    check(s.mem.total == 0 && s.mem.free_ == 0, "snapshot: memory reads as zero");
    check(s.cpu_pct[0] == 0.0 && s.cpu_pct[3] == 0.0,
          "snapshot: CPU reads as zero instead of dividing by zero");
    check(s.nprocs == 1, "snapshot: processes still collected without global data");
    snapshot_free(&s);

    /* --- processes whose stat cannot be read (EACCES) ---------------- */
    base_proc(root3);
    mkdir_in(root3, "31");
    copy(root3, "31/stat", "tests/fixtures/basic/3/stat");
    copy(root3, "31/statm", "tests/fixtures/basic/3/statm");
    copy(root3, "31/status", "tests/fixtures/basic/3/status");
    snprintf(path, sizeof path, "%s/31/stat", root3);
    check(chmod(path, 0000) == 0, "snapshot: chmod the unreadable stat");
    proc_root_set(root3);
    refresh(&s, PROC_NEED_SHR);
    if (geteuid() != 0) {
        check(s.nprocs == 2 && s.ndenied >= 1,
              "snapshot: EACCES process counted in ndenied and dropped");
        check(s.ndenied == 1, "snapshot: ndenied counts processes, not files");
    } else {
        check(s.nprocs == 3, "snapshot: root can read the chmodded stat");
    }
    snapshot_free(&s);

    snprintf(cmd, sizeof cmd, "rm -rf '%s' '%s' '%s'", root, root2, root3);
    if (system(cmd) != 0) { /* best effort */ }

    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
