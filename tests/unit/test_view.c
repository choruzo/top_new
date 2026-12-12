/*
 * test_view.c - the phase 8 cgroup filter. Absolute paths are matched against
 * the full cgroup path of the process (so "/a/b" is below "/a/b" but not
 * "/a/bc"); paths without a leading '/' are the short cgroup_get() form the
 * UI gets from the cgroups panel. Unknown cgroups never match.
 */
#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cmdline.h"
#include "procinfo.h"
#include "snapshot.h"
#include "util.h"
#include "view.h"
#include "watch.h"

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

static void make_pid(const char *root, int pid, const char *cgroup)
{
    char dir[512], rel[64];

    snprintf(dir, sizeof dir, "%s/%d", root, pid);
    if (mkdir(dir, 0700) != 0) {
        perror(dir);
        exit(1);
    }
    if (cgroup) {
        snprintf(rel, sizeof rel, "%d/cgroup", pid);
        put(root, rel, cgroup);
    }
}

static int seen(const snapshot_t *s, int pid)
{
    return view_find_pid(s, pid) >= 0;
}

int main(void)
{
    char root[] = "/tmp/mtop-view-XXXXXX";
    char cmd[600];
    proc_t procs[5];
    snapshot_t s;
    size_t i;

    if (!mkdtemp(root)) {
        perror("mkdtemp");
        return 1;
    }
    make_pid(root, 10, "0::/a/b\n");
    make_pid(root, 11, "0::/a/b/c\n");
    make_pid(root, 12, "0::/a/bc\n");
    make_pid(root, 13, "0::/x/a/b\n");
    make_pid(root, 14, NULL);            /* unknown cgroup */

    memset(&s, 0, sizeof s);
    memset(procs, 0, sizeof procs);
    for (i = 0; i < 5; i++) {
        procs[i].pid = 10 + (int)i;
        procs[i].starttime = 1000 + procs[i].pid;
    }
    s.procs = procs;
    s.nprocs = 5;

    proc_root_set(root);
    cgroup_free();
    view_set_text("");
    view_set_user(0, 0);
    view_set_hide_kthreads(0);
    view_set_cmdline(0);
    view_set_only_watched(0);

    /* Absolute path: component boundary, full cgroup path. */
    view_set_cgroup("/a/b");
    check(!strcmp(view_cgroup(), "/a/b"), "view: cgroup path kept");
    check(view_needs() == PROC_NEED_CGROUP, "view: cgroup filter asks for CGROUP");
    check(view_filtered(), "view: cgroup filter counts as filtered");
    view_build(&s);
    check(view_count() == 2 && seen(&s, 10) && seen(&s, 11),
          "view: /a/b matches itself and /a/b/c only");
    check(!seen(&s, 12) && !seen(&s, 13) && !seen(&s, 14),
          "view: /a/b does not match /a/bc, siblings or unknown");

    /* Trailing slash is the same path. */
    view_set_cgroup("/a/b/");
    view_build(&s);
    check(view_count() == 2 && seen(&s, 10) && seen(&s, 11),
          "view: trailing slash ignored");

    /* Short form: what cgroup_get() returns for the cgroups panel. The
     * child /a/b/c must still be below its group. */
    view_set_cgroup("a/b");
    view_build(&s);
    check(view_count() == 3 && seen(&s, 10) && seen(&s, 11) && seen(&s, 13),
          "view: short cgroup filter uses the cgroup_get() form, children too");
    check(!seen(&s, 12) && !seen(&s, 14),
          "view: short form keeps the component boundary");

    /* Root matches every process whose cgroup is known. */
    view_set_cgroup("/");
    view_build(&s);
    check(view_count() == 4 && !seen(&s, 14),
          "view: / matches every known cgroup, unknown still excluded");

    view_set_cgroup("/nothing/here");
    view_build(&s);
    check(view_count() == 0, "view: unmatched cgroup hides everything");

    /* Off again. */
    view_set_cgroup(NULL);
    view_build(&s);
    check(view_count() == 5, "view: empty path disables the filter");
    check(view_needs() == 0 && !view_filtered(),
          "view: no cgroup need when the filter is off");

    /* Only watched matches (pid, starttime), so a recycled PID does not
     * reappear as the process the user selected. */
    watch_free();
    view_set_only_watched(1);
    check(watch_add(10, 1010, "ten") == 0, "view: watch the first identity");
    view_build(&s);
    check(view_count() == 1 && seen(&s, 10),
          "view: only-watched shows the watched identity");
    procs[0].starttime = 9999;           /* same PID, new process */
    view_build(&s);
    check(view_count() == 0 && !seen(&s, 10),
          "view: only-watched hides a recycled PID");
    view_set_only_watched(0);
    watch_free();

    cgroup_free();
    view_free();
    cmdline_free();
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", root);
    if (system(cmd) != 0) { /* best effort */ }

    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
