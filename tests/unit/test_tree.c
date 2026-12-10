/*
 * test_tree.c - unit tests for the phase 3 tree order: roots and orphans,
 * sibling order from the view, collapsing by (pid, starttime), the cycle
 * guard and the continuation bits.
 */
#define _GNU_SOURCE

#include <stdio.h>
#include <string.h>

#include "tree.h"
#include "view.h"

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

static void reset_view(void)
{
    view_set_text("");
    view_set_user(0, 0);
    view_set_hide_kthreads(0);
    view_set_cmdline(0);
    view_set_only_watched(0);
}

static int row_of(const snapshot_t *s, int pid)
{
    return tree_find_pid(s, pid);
}

static int row_pid(const snapshot_t *s, size_t i)
{
    const tree_row_t *r = tree_row(i);

    return r ? view_get(s, r->vidx)->pid : -1;
}

int main(void)
{
    proc_t ps[6];
    snapshot_t s;

    memset(&s, 0, sizeof s);
    reset_view();

    /* --- roots, an orphan and sibling order from the view ---------- */
    memset(ps, 0, sizeof ps);
    ps[0].pid = 10; ps[0].ppid = 999; ps[0].starttime = 100; /* orphan */
    ps[1].pid = 1;  ps[1].ppid = 0;   ps[1].starttime = 101;
    ps[2].pid = 3;  ps[2].ppid = 1;   ps[2].starttime = 103;
    ps[3].pid = 2;  ps[3].ppid = 1;   ps[3].starttime = 102;
    ps[4].pid = 4;  ps[4].ppid = 3;   ps[4].starttime = 104;
    s.procs = ps;
    s.nprocs = 5;

    view_build(&s);
    tree_build(&s);

    check(tree_count() == 5, "tree: every process appears once");
    check(row_pid(&s, 0) == 10, "tree: missing parent becomes a root");
    check(row_pid(&s, 1) == 1, "tree: ppid 0 becomes a root");
    check(row_pid(&s, 2) == 3, "tree: first child keeps view order");
    check(row_pid(&s, 3) == 4, "tree: grandchild follows its parent");
    check(row_pid(&s, 4) == 2, "tree: second child keeps view order");
    check(tree_row(0)->depth == 0 && tree_row(1)->depth == 0,
          "tree: roots at depth 0");
    check(tree_row(2)->depth == 1 && tree_row(3)->depth == 2,
          "tree: depth follows the parent chain");
    check(tree_row(0)->last == 0 && tree_row(1)->last == 1,
          "tree: last root marked");
    check(tree_row(2)->last == 0 && tree_row(4)->last == 1,
          "tree: last child marked");
    check(tree_row(1)->has_kids && tree_row(2)->has_kids &&
          !tree_row(3)->has_kids, "tree: has_kids");
    check(tree_row(0)->cont == 0 && tree_row(3)->cont == 1,
          "tree: continuation bits");

    /* --- collapsing keyed by (pid, starttime) ---------------------- */
    tree_set_collapsed(3, 103, 1);
    check(tree_is_collapsed(3, 103), "collapse: state stored");
    tree_build(&s);
    check(tree_count() == 4, "collapse: descendants left out");
    check(row_of(&s, 4) < 0, "collapse: hidden child not found");
    check(row_of(&s, 3) >= 0 && tree_row((size_t)row_of(&s, 3))->collapsed,
          "collapse: parent keeps its row, marked collapsed");

    tree_set_collapsed(3, 103, 0);
    tree_set_collapsed(3, 104, 1);       /* different starttime: recycled */
    tree_build(&s);
    check(!tree_is_collapsed(3, 103), "collapse: stale starttime forgotten");
    check(tree_count() == 5, "collapse: current process starts open");

    tree_set_collapsed(3, 103, 1);
    tree_build(&s);
    tree_expand_all();
    tree_build(&s);
    check(tree_count() == 5, "collapse: expand_all restores rows");

    /* --- a parent hidden by the user filter leaves orphans at root --- */
    memset(ps, 0, sizeof ps);
    ps[0].pid = 1;  ps[0].ppid = 0; ps[0].uid = 0; ps[0].starttime = 110;
    ps[1].pid = 2;  ps[1].ppid = 1; ps[1].uid = 1; ps[1].starttime = 111;
    ps[2].pid = 3;  ps[2].ppid = 2; ps[2].uid = 1; ps[2].starttime = 112;
    ps[3].pid = 4;  ps[3].ppid = 0; ps[3].uid = 1; ps[3].starttime = 113;
    s.nprocs = 4;
    view_set_user(1, 1);         /* pid 1 is invisible, like hidepid */
    view_build(&s);
    tree_build(&s);
    check(tree_count() == 3, "hidepid: only visible processes in the tree");
    check(row_pid(&s, 0) == 2 && tree_row(0)->depth == 0,
          "hidepid: invisible parent makes the child a root");
    check(row_pid(&s, 1) == 3 && tree_row(1)->depth == 1,
          "hidepid: visible parent/child relation kept");
    reset_view();

    /* --- a ppid cycle must not loop and visits each process once --- */
    memset(ps, 0, sizeof ps);
    ps[0].pid = 20; ps[0].ppid = 21; ps[0].starttime = 200;
    ps[1].pid = 21; ps[1].ppid = 20; ps[1].starttime = 201;
    ps[2].pid = 22; ps[2].ppid = 20; ps[2].starttime = 202;
    s.nprocs = 3;
    view_build(&s);
    tree_build(&s);
    check(tree_count() == 3, "cycle: all processes emitted once");
    check(row_of(&s, 20) >= 0 && row_of(&s, 21) >= 0 &&
          row_of(&s, 22) >= 0, "cycle: cycle broken into roots and children");
    {
        size_t i;
        unsigned maxd = 0;

        for (i = 0; i < tree_count(); i++)
            if (tree_row(i)->depth > maxd)
                maxd = tree_row(i)->depth;
        check(maxd < TREE_DEPTH_MAX, "cycle: depth stays bounded");
    }

    /* --- ppid == pid is a root too -------------------------------- */
    memset(ps, 0, sizeof ps);
    ps[0].pid = 30; ps[0].ppid = 30; ps[0].starttime = 300;
    ps[1].pid = 31; ps[1].ppid = 30; ps[1].starttime = 301;
    s.nprocs = 2;
    view_build(&s);
    tree_build(&s);
    check(tree_count() == 2 && row_pid(&s, 0) == 30 &&
          tree_row(0)->depth == 0 && tree_row(1)->depth == 1,
          "tree: self parent becomes a root");

    /* --- continuation bits on a two-level branch ------------------ */
    memset(ps, 0, sizeof ps);
    ps[0].pid = 1; ps[0].ppid = 0; ps[0].starttime = 400;
    ps[1].pid = 2; ps[1].ppid = 1; ps[1].starttime = 401;
    ps[2].pid = 3; ps[2].ppid = 2; ps[2].starttime = 402;
    ps[3].pid = 4; ps[3].ppid = 2; ps[3].starttime = 403;
    ps[4].pid = 5; ps[4].ppid = 1; ps[4].starttime = 404;
    ps[5].pid = 6; ps[5].ppid = 5; ps[5].starttime = 405;
    s.nprocs = 6;
    view_build(&s);
    tree_build(&s);
    check(tree_count() == 6, "cont: all rows present");
    check(tree_row(1)->cont == 1, "cont: depth 1 keeps ancestor line");
    check(tree_row(2)->cont == 3, "cont: depth 2 sets both lines");
    check(tree_row(3)->cont == 1, "cont: last child clears its own line");
    check(tree_row(5)->cont == 0, "cont: last branch has no lines");
    check(tree_row(2)->depth == 2 && tree_row(3)->depth == 2 &&
          tree_row(5)->depth == 2, "cont: siblings share depth");

    /* --- thread mode: threads hang under their process (tgid), before
     * its child processes, even when the sort puts them elsewhere ------ */
    memset(ps, 0, sizeof ps);
    /* thread entries carry the process's ppid, as task/<tid>/stat does */
    ps[0].pid = 21; ps[0].tgid = 20; ps[0].ppid = 1; ps[0].starttime = 210;
    ps[1].pid = 1;  ps[1].tgid = 1;  ps[1].ppid = 0; ps[1].starttime = 100;
    ps[2].pid = 30; ps[2].tgid = 30; ps[2].ppid = 20; ps[2].starttime = 300;
    ps[3].pid = 20; ps[3].tgid = 20; ps[3].ppid = 1; ps[3].starttime = 200;
    ps[4].pid = 22; ps[4].tgid = 20; ps[4].ppid = 1; ps[4].starttime = 220;
    ps[5].pid = 99; ps[5].tgid = 98; ps[5].ppid = 1; ps[5].starttime = 990;
    s.procs = ps;
    s.nprocs = 6;
    view_build(&s);
    tree_build(&s);
    check(tree_count() == 6, "threads: every entry appears once");
    check(row_pid(&s, 0) == 1, "threads: init is the root");
    check(row_pid(&s, 1) == 20, "threads: process under its parent");
    check(row_pid(&s, 2) == 21 && row_pid(&s, 3) == 22,
          "threads: threads first under their process, in view order");
    check(row_pid(&s, 4) == 30, "threads: child process after the threads");
    check(tree_row(2)->depth == 2 && tree_row(4)->depth == 2,
          "threads: threads and children share a depth");
    check(row_pid(&s, 5) == 99 && tree_row(5)->depth == 1,
          "threads: a thread whose process is filtered out uses its ppid");
    check(tree_row(1)->has_kids, "threads: the process has kids");

    tree_free();
    view_free();

    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
