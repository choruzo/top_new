/*
 * test_robust.c - phase 8 edge cases of the /proc readers: processes that
 * die in the middle of a read, empty/truncated files, comm with spaces and
 * parentheses, long / non-UTF-8 command lines, permission errors and the
 * cgroup cache when a PID is recycled.
 */
#define _GNU_SOURCE

#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "procinfo.h"
#include "proc.h"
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

static void put(const char *root, const char *rel, const void *data, size_t len)
{
    char path[512];
    int fd;

    snprintf(path, sizeof path, "%s/%s", root, rel);
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        perror(path);
        exit(1);
    }
    if (write(fd, data, len) != (ssize_t)len) {
        perror(path);
        exit(1);
    }
    close(fd);
}

static void text(const char *root, const char *rel, const char *s)
{
    put(root, rel, s, strlen(s));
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

/* A valid proc_t-sized stat line with a deliberately odd comm. */
static void stat_line(char *buf, size_t cap, int pid, const char *comm,
                      unsigned long long starttime)
{
    snprintf(buf, cap,
             "%d (%s) S 1 %d %d 0 -1 4194560 0 0 0 0 200 100 0 0 20 0 3 0 "
             "%llu 5000 750 0 0\n",
             pid, comm, pid, pid, starttime);
}

static void make_proc(const char *root, int pid, const char *comm,
                      unsigned long long starttime)
{
    char dir[32], rel[64], buf[512];

    snprintf(dir, sizeof dir, "%d", pid);
    mkdir_in(root, dir);
    snprintf(rel, sizeof rel, "%d/stat", pid);
    stat_line(buf, sizeof buf, pid, comm, starttime);
    text(root, rel, buf);
    snprintf(rel, sizeof rel, "%d/statm", pid);
    text(root, rel, "500 750 50\n");
    snprintf(rel, sizeof rel, "%d/status", pid);
    text(root, rel, "Name:\ttest\nUid:\t1234\t1234\t0\t0\n");
}

int main(void)
{
    char root[] = "/tmp/mtop-robust-XXXXXX";
    char cmd[600], path[512], stat[512];
    proc_t p;
    procinfo_t *pi;

    if (!mkdtemp(root)) {
        perror("mkdtemp");
        return 1;
    }
    mkdir_in(root, "10");
    mkdir_in(root, "10/fd");
    put(root, "10/fd/0", "", 0);
    stat_line(stat, sizeof stat, 10, "weird ) name", 300);
    text(root, "10/stat", stat);
    text(root, "10/statm", "500 750 50\n");
    text(root, "10/status", "Name:\tweird\nUid:\t1234\t1234\t0\t0\nGid:\t5678\t5678\t0\t0\n");
    put(root, "10/smaps_rollup", "", 0);
    {
        static unsigned char longcmd[12000];

        memset(longcmd, 'a', sizeof longcmd);
        longcmd[0] = 0xff;              /* invalid UTF-8, kept as bytes */
        longcmd[1] = 0x80;
        longcmd[2] = ' ';
        put(root, "10/cmdline", longcmd, sizeof longcmd);
    }
    text(root, "10/io", "rchar: 1\n");
    snprintf(path, sizeof path, "%s/10/io", root);
    if (chmod(path, 0000) != 0) {
        perror(path);
        return 1;
    }

    proc_root_set(root);
    sysconst_init();
    cgroup_free();

    /* stat/statm readable, everything optional missing or denied. */
    check(read_one_proc_ex(10, &p,
                           PROC_NEED_SHR | PROC_NEED_IO | PROC_NEED_SMAPS |
                           PROC_NEED_FDS | PROC_NEED_CGROUP) == 0,
          "robust: readable stat/statm still yield a process");
    check(!strcmp(p.comm, "weird ) name") && p.state == 'S' &&
          p.starttime == 300 && p.nthreads == 3,
          "robust: comm with spaces and ')' parsed to the end");
    check(p.shr == 50 * (unsigned long long)sysconst()->page_size,
          "robust: SHR from statm");
    check(p.io_read == ULLONG_MAX && p.io_write == ULLONG_MAX,
          "robust: denied io is unknown, not zero");
    check(p.pss == ULLONG_MAX && p.swap == ULLONG_MAX,
          "robust: empty smaps is unknown, not zero");
    check(p.nfds == 1, "robust: fd count works without other files");
    check(p.uid == 1234, "robust: truncated status still gives Uid");
    check(!*cgroup_get(p.pid, p.starttime), "robust: missing cgroup is empty");

    pi = procinfo_open(10, p.starttime);
    check(pi && pi->alive, "robust: detail handle opens");
    if (pi) {
        check(pi->have_io == PI_DENIED, "robust: denied io reported as denied");
        check(pi->have_mem == PI_NO, "robust: empty smaps reported as unknown");
        check(pi->have_fds == PI_YES && pi->nfds == 1, "robust: detail fd count");
        check(pi->have_cgroup == PI_NO && !pi->cgroup[0],
              "robust: missing cgroup in the detail");
        check(pi->have_cmdline == PI_YES &&
              strlen(pi->cmdline) == PI_TEXT_MAX - 1,
              "robust: very long cmdline is bounded");
        check((unsigned char)pi->cmdline[0] == 0xff &&
              (unsigned char)pi->cmdline[1] == 0x80,
              "robust: non-UTF-8 cmdline bytes are preserved");
        procinfo_close(pi);
    }

    /* A file that disappears between the stat and the statm read. */
    snprintf(path, sizeof path, "%s/10/statm", root);
    check(unlink(path) == 0, "robust: remove statm");
    memset(&p, 0xAA, sizeof p);
    check(read_one_proc_ex(10, &p, PROC_NEED_SHR) == -1,
          "robust: stat without statm is dropped, not half-read");
    check(p.pid == 10 && p.shr == 0,
          "robust: failed read leaves no values from another process");

    /* Empty/truncated statm and a missing stat. */
    make_proc(root, 11, "short", 301);
    text(root, "11/statm", "12 34\n");
    check(read_one_proc_ex(11, &p, PROC_NEED_SHR) == -1,
          "robust: truncated statm is dropped");
    mkdir_in(root, "12");
    text(root, "12/statm", "500 750 50\n");
    check(read_one_proc_ex(12, &p, PROC_NEED_SHR) == -1,
          "robust: statm without stat is dropped");
    text(root, "12/stat", "12 (broken");
    check(read_one_proc_ex(12, &p, PROC_NEED_SHR) == -1,
          "robust: truncated stat line is dropped");

    /* A stat that is a directory: open works, read fails. */
    mkdir_in(root, "14");
    mkdir_in(root, "14/stat");
    check(read_one_proc_ex(14, &p, 0) == -1,
          "robust: unreadable stat is dropped without crashing");

    /* Status without a Uid line: the process is still valid, uid 0. */
    make_proc(root, 13, "nouser", 302);
    text(root, "13/status", "Name:\tnouser\n");
    check(read_one_proc_ex(13, &p, 0) == 0 && p.uid == 0,
          "robust: status without Uid falls back to uid 0");

    /* Empty cgroup file means unknown, never the previous path. */
    make_proc(root, 15, "cg", 303);
    text(root, "15/cgroup", "");
    check(!*cgroup_get(15, 303), "robust: empty cgroup is unknown");
    cgroup_free();
    text(root, "15/cgroup", "0::/old/path\n");
    check(!strcmp(cgroup_get(15, 303), "old/path"),
          "robust: cgroup read for a live process");
    text(root, "15/cgroup", "0::/changing/path\n");
    check(!strcmp(cgroup_get(15, 303), "old/path"),
          "robust: cgroup cached by (pid, starttime)");
    text(root, "15/cgroup", "0::/new/path\n");
    {
        proc_t entry;

        memset(&entry, 0, sizeof entry);
        entry.pid = 15;
        entry.starttime = 304;
        cgroup_gc(&entry, 1);
        check(!strcmp(cgroup_get(15, 304), "new/path"),
              "robust: recycled PID reads the new cgroup");
    }

    /* A process that does not exist at all. */
    check(read_one_proc_ex(9999, &p, 0) == -1,
          "robust: missing process is dropped");

    cgroup_free();
    snprintf(cmd, sizeof cmd, "chmod 600 '%s/10/io'; rm -rf '%s'", root, root);
    if (system(cmd) != 0) { /* best effort */ }

    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
