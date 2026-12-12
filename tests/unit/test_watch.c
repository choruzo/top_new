/*
 * test_watch.c - unit tests for the watched-process table: add/remove,
 * death detection with a recycled PID, the name rule and its ignore list,
 * the sample ring and the pending-event queue.
 */
#define _GNU_SOURCE

#include <stdio.h>
#include <string.h>

#include "util.h"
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

static void fill(proc_t *p, int pid, unsigned long long starttime,
                 const char *comm, double pcpu, unsigned long long rss,
                 int nthreads)
{
    memset(p, 0, sizeof *p);
    p->pid = pid;
    p->starttime = starttime;
    p->pcpu = pcpu;
    p->rss = rss;
    p->nthreads = nthreads;
    if (comm) {
        strncpy(p->comm, comm, sizeof p->comm - 1);
        p->comm[sizeof p->comm - 1] = '\0';
    }
}

static snapshot_t snap(proc_t *p, size_t n)
{
    snapshot_t s;

    memset(&s, 0, sizeof s);
    s.procs = p;
    s.nprocs = n;
    return s;
}

int main(void)
{
    proc_t p;
    snapshot_t s;
    const watch_t *w;
    char ev[128];
    int k;

    /* --- add, duplicate, remove ---------------------------------- */
    watch_free();
    check(watch_add(100, 1000, NULL) == 0, "watch: add");
    check(watch_add(100, 1000, NULL) == 1, "watch: duplicate add");
    check(watch_contains(100), "watch: contains");
    check(watch_contains_id(100, 1000), "watch: contains id");
    check(!watch_contains_id(100, 2000), "watch: recycled pid is a different identity");
    check(watch_add(101, 1001, "worker") == 0, "watch: second add");
    check(watch_remove(101) == 0, "watch: remove");
    check(!watch_contains(101), "watch: removed is gone");
    check(watch_remove(101) == -1, "watch: remove twice");

    /* --- sampling from the snapshot plus the fd count ------------- */
    watch_free();
    proc_root_set("tests/fixtures/basic");
    check(watch_add(3, 30, NULL) == 0, "watch: add sampled process");
    fill(&p, 3, 30, "sampled", 7.5, 1234, 5);
    s = snap(&p, 1);
    watch_update(&s);
    w = watch_get(0);
    check(w && w->alive, "watch: live entry stays alive");
    check(w && strcmp(w->comm, "sampled") == 0, "watch: comm filled");
    check(watch_value(w, WATCH_CPU, 0) == 7.5, "watch: cpu sample");
    check(watch_value(w, WATCH_RSS, 0) == 1234.0, "watch: rss sample");
    check(watch_value(w, WATCH_THREADS, 0) == 5.0, "watch: thread sample");
    check(watch_value(w, WATCH_FDS, 0) == 3.0, "watch: fd count sample");

    /* --- death detection; a recycled PID is not the same process -- */
    watch_free();
    watch_add(100, 1000, NULL);
    fill(&p, 100, 1000, "firefox", 1.0, 4096, 2);
    s = snap(&p, 1);
    watch_update(&s);
    check(watch_get(0)->alive && watch_get(0)->count == 1,
          "watch: death baseline sample");

    fill(&p, 100, 2000, "firefox", 2.0, 8192, 3);   /* recycled PID */
    s = snap(&p, 1);
    watch_update(&s);
    check(!watch_get(0)->alive, "watch: different starttime means death");
    check(watch_get(0)->died != 0, "watch: death time recorded");
    check(watch_get(0)->count == 1, "watch: no sample after death");

    fill(&p, 100, 1000, "firefox", 3.0, 16384, 4);  /* original PID back */
    s = snap(&p, 1);
    watch_update(&s);
    check(!watch_get(0)->alive, "watch: dead entry is not resurrected");

    check(watch_take_event(ev, sizeof ev) == 1, "watch: death event queued");
    check(strstr(ev, "watched process 100") != NULL &&
          strstr(ev, "firefox") != NULL &&
          strstr(ev, "exited at") != NULL, "watch: event text");
    check(watch_take_event(ev, sizeof ev) == 0, "watch: one event per death");
    watch_forget_dead();
    check(watch_count() == 0, "watch: forget dead");

    /* --- name rule and the ignore list --------------------------- */
    watch_free();
    watch_set_name("FIRE");
    check(strcmp(watch_name(), "FIRE") == 0, "watch: name pattern stored");
    {
        proc_t ps[3];

        fill(&ps[0], 200, 2000, "Firefox", 0.5, 1024, 1);
        fill(&ps[1], 201, 2001, "firefox-bin", 0.5, 2048, 1);
        fill(&ps[2], 202, 2002, "bash", 0.5, 3072, 1);
        s = snap(ps, 3);
        watch_update(&s);
        check(watch_count() == 2, "watch: name rule adds both matches");
        check(watch_contains(200) && watch_contains(201),
              "watch: case-insensitive name match");
        check(!watch_contains(202), "watch: non-match ignored");
        check(watch_get(0)->by_name && watch_get(1)->by_name,
              "watch: name entries marked by_name");

        check(watch_remove(200) == 0, "watch: remove a name match");
        watch_update(&s);
        check(watch_count() == 1 && !watch_contains(200),
              "watch: hand removal is not re-added by name");
        check(watch_contains(201), "watch: other match stays");

        watch_set_name("");
        check(watch_add(200, 2000, "Firefox") == 0 &&
              watch_contains(200), "watch: manual add clears the ignore");
        watch_set_name("");
    }

    /* --- sample ring: wrap and chronological order ---------------- */
    watch_free();
    watch_add(300, 3000, NULL);
    for (k = 0; k < WATCH_HIST + 5; k++) {
        fill(&p, 300, 3000, "ring", (double)k, (unsigned long long)k * 100,
             1 + k);
        s = snap(&p, 1);
        watch_update(&s);
    }
    w = watch_get(0);
    check(w && w->count == WATCH_HIST, "watch: ring holds WATCH_HIST samples");
    check(watch_value(w, WATCH_CPU, WATCH_HIST - 1) ==
          (double)(WATCH_HIST + 4), "watch: newest sample is the last one");
    check(watch_value(w, WATCH_CPU, 0) == 5.0,
          "watch: oldest kept sample after wrap");
    check(watch_value(w, WATCH_RSS, 0) == 500.0,
          "watch: rss keeps the same order");
    check(watch_value(w, WATCH_THREADS, WATCH_HIST - 1) ==
          (double)(WATCH_HIST + 5), "watch: threads newest sample");

    /* --- event queue drops the oldest when full ------------------ */
    watch_free();
    for (k = 0; k < 10; k++)
        watch_add(1000 + k, 5000 + (unsigned long long)k, NULL);
    memset(&s, 0, sizeof s);
    watch_update(&s);                 /* every entry vanished */
    check(watch_count() == 10, "watch: many dead entries kept");
    check(watch_take_event(ev, sizeof ev) == 1 &&
          strstr(ev, "process 1002") != NULL, "watch: oldest event dropped");
    for (k = 0; k < 7; k++)
        check(watch_take_event(ev, sizeof ev) == 1, "watch: drained events");
    check(strstr(ev, "process 1009") != NULL, "watch: newest event last");
    check(watch_take_event(ev, sizeof ev) == 0, "watch: queue empty");

    /* --- name rule re-adds a recycled pid whose old entry is dead -- */
    watch_free();
    watch_set_name("fire");
    fill(&p, 400, 4000, "fire", 1.0, 1024, 1);
    s = snap(&p, 1);
    watch_update(&s);
    check(watch_count() == 1 && watch_get(0)->alive &&
          watch_get(0)->starttime == 4000, "watch: name rule adds first identity");
    fill(&p, 400, 5000, "bash", 1.0, 1024, 1);
    s = snap(&p, 1);
    watch_update(&s);                 /* pid 400 died and came back as bash */
    check(watch_count() == 1 && !watch_get(0)->alive,
          "watch: recycled pid without the name is dead");
    fill(&p, 400, 6000, "fire", 2.0, 2048, 2);
    s = snap(&p, 1);
    watch_update(&s);                 /* same pid, new identity, name matches */
    check(watch_count() == 1 && watch_get(0)->alive &&
          watch_get(0)->starttime == 6000,
          "watch: name rule re-adds a process after its pid was reused");
    check(watch_value(watch_get(0), WATCH_CPU, 0) == 2.0,
          "watch: re-added identity starts a fresh ring");
    watch_set_name("");

    watch_free();
    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
