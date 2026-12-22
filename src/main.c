/*
 * main.c - command line, startup and the batch/interactive loops.
 */
#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#include "cmdline.h"
#include "compare.h"
#include "config.h"
#include "container.h"
#include "snapshot.h"
#include "term.h"
#include "setup.h"
#include "ui.h"
#include "guard.h"
#include "output.h"
#include "procinfo.h"
#include "profile.h"
#include "sysstats.h"
#include "util.h"
#include "view.h"
#include "capture.h"
#include "diagnosis.h"
#include "timeline.h"
#include "watch.h"

#define VERSION "1.4-dev"

/*
 * Resize coalescing: redraw once no SIGWINCH has arrived for RESIZE_QUIET
 * seconds, but never later than RESIZE_MAX after the first one of a burst.
 * The last redraw always uses the final size.
 */
#define RESIZE_QUIET 0.030
#define RESIZE_MAX   0.100

static void usage(FILE *out)
{
    fprintf(out,
        "usage: mtop [options]\n"
        "\n"
        "  -b   batch mode, plain text (default when stdout is not a tty)\n"
        "  -d   refresh delay in seconds (0.1 to 3600, default 2.0)\n"
        "  -n   stop after N frames (default: run until quit)\n"
        "  --diagnose       report anomalies per sample (batch, also with --replay)\n"
        "                   (--json: one JSON object per sample)\n"
        "  --exit-code      with --diagnose, exit with status 3 if anything was reported\n"
        "  --history MIN    F7 history in minutes (0 disables, default 5, max 60)\n"
        "  --record FILE    write samples to a new private recording\n"
        "  --replay FILE    browse a recording (batch: print summaries)\n"
        "  --compare A B    compare two recordings, A baseline to B (with --json)\n"
        "  --config FILE    read settings from FILE\n"
        "                   (default $XDG_CONFIG_HOME/mtop/mtoprc, else\n"
        "                    $HOME/.config/mtop/mtoprc)\n"
        "  --profile NAME   apply the saved profile NAME (\"\" = none)\n"
        "  --list-profiles  print the saved profile names, one per line\n"
        "  --colors=MODE    color depth: auto, none, 8, 16, 256 or true\n"
        "  --ascii          use an ASCII-only glyph set\n"
        "  --no-mouse       disable mouse support\n"
        "  --layout EXPR    panel layout, e.g. \"vsplit(40%%, hsplit(50%%, cpu, topmem), procs)\"\n"
        "                   or a preset: default, server, laptop\n"
        "  --columns LIST   process columns, e.g. \"pid user cpu mem res state time command\"\n"
        "  --sort COL       sort column (any --columns id: pid user pri ni virt res\n"
        "                   shr state cpu mem time command threads tgid io_r io_w\n"
        "                   fds pss swap gpu gpu_mem cgroup net_rx net_tx);\n"
        "                   '-' prefix descends, '+' ascends\n"
        "  -u USER          only show processes of USER (name or numeric uid)\n"
        "  --cmdline        show the full command line instead of the process name\n"
        "  --hide-kthreads  hide kernel threads\n"
        "  --tree           start in tree view\n"
        "  -H, --threads    show threads instead of processes (grouped in --tree)\n"
        "\n"
        "guard (rules that act on processes; see README):\n"
        "  --rule RULE      add a rule, e.g. \"name:stress rss > 2G for 5s -> term\"\n"
        "                   (may be repeated; also \"rule = ...\" in mtoprc)\n"
        "  --dry-run        evaluate and log the rules, never act\n"
        "  --guard          run the rules without a UI, logging to stderr\n"
        "  --guard-interval S  seconds between guard samples (default 0.25)\n"
        "  --ttl S          longest life of a headless or detached guard (default 3600)\n"
        "  --guard-log FILE also write the guard log as JSON lines to FILE ('-' = stdout)\n"
        "  --guard-list     list guards left running in the background\n"
        "  --guard-stop PID stop one of them\n"
        "  mtop [options] -- CMD [ARGS]  launch CMD as a watched test\n"
        "\n"
        "  -p, --pid PID[,PID...]  watch these processes (in batch mode, list only them)\n"
        "  --watch-name STR also watch processes whose name contains STR\n"
        "  --proc-root DIR  read all process data from DIR (default /proc)\n"
        "                   (MTOP_PROC_ROOT sets the same root)\n"
        "  --sys-root DIR   read sysfs data (temperatures, disks) from DIR\n"
        "                   (default /sys; MTOP_SYS_ROOT sets the same root)\n"
        "  --bench N        time N refreshes with SHR and N without, no drawing\n"
        "  --bench-draw N   time N frames drawn at 200x60 (nothing is written)\n"
        "  --json           machine-readable output, one JSON object per frame\n"
        "  --csv            CSV of the active columns (implies -b)\n"
        "  -h   this help\n"
        "  -V   version\n");
}

/*
 * Apply one command-line setting with the same validation as mtoprc. Prints
 * "mtop: LABEL: message" on failure.
 */
static int apply_opt(config_t *cfg, const char *label,
                     const char *key, const char *value)
{
    char err[256];

    if (config_set(cfg, key, value, err, sizeof err) != 0) {
        fprintf(stderr, "mtop: %s: %s\n", label, err);
        return -1;
    }
    return 0;
}

static void sleep_secs(double secs)
{
    struct timespec ts;

    ts.tv_sec = (time_t)secs;
    ts.tv_nsec = (long)((secs - (double)ts.tv_sec) * 1e9);
    nanosleep(&ts, NULL);
}

/* Collect N frames with no drawing, then report per-frame time and peak RSS. */
static void bench_pass(snapshot_t *snap, long frames, const char *label,
                       unsigned need)
{
    double total_ms = 0.0, worst_ms = 0.0;
    long i;

    for (i = 0; i < frames; i++) {
        double t0 = mono(), ms;

        snapshot_refresh_ex(snap, 'N', need);
        ms = (mono() - t0) * 1000.0;
        total_ms += ms;
        if (ms > worst_ms)
            worst_ms = ms;
    }
    printf("  %s:\n", label);
    printf("    mean: %.3f ms/frame\n", total_ms / (double)frames);
    printf("    max:  %.3f ms/frame\n", worst_ms);
}

static int run_bench(long frames)
{
    snapshot_t snap;
    struct rusage ru;

    snapshot_init(&snap);
    printf("bench: %ld frames with SHR, %ld without\n", frames, frames);
    bench_pass(&snap, frames, "default view (with SHR)", PROC_NEED_DEFAULT);
    bench_pass(&snap, frames, "without SHR (statm not read)", 0);
    snapshot_free(&snap);
    if (getrusage(RUSAGE_SELF, &ru) == 0)
        printf("  peak RSS: %ld kB\n", ru.ru_maxrss);
    return 0;
}

/* Collect a frame with only the data the UI shows, then let it sort. */
static unsigned g_need;

/*
 * Fill the watch list from watch_pids / watch_name. A PID that does not
 * exist is an error, like an unknown user. In batch mode the list shows
 * only the watched processes.
 */
static int setup_watch(const config_t *cfg, int batch)
{
    const char *q = cfg->watch_pids;

    while (*q) {
        char *end;
        long pid;
        unsigned long long st;

        while (*q == ',' || *q == ' ')
            q++;
        if (!*q)
            break;
        pid = strtol(q, &end, 10);
        if (end == q || pid <= 0 || pid > 0x7fffffffL) {
            fprintf(stderr, "mtop: -p: bad PID list '%s'\n", cfg->watch_pids);
            return -1;
        }
        q = end;
        if (proc_starttime_ex((int)pid, &st) != 0) {
            if (errno == EACCES || errno == EPERM)
                fprintf(stderr,
                        "mtop: -p: cannot read process %ld: permission denied "
                        "(is /proc mounted with hidepid?)\n", pid);
            else if (errno == ENOENT || errno == ESRCH)
                fprintf(stderr, "mtop: -p: no such process %ld\n", pid);
            else
                fprintf(stderr, "mtop: -p: cannot read process %ld: %s\n",
                        pid, strerror(errno));
            return -1;
        }
        if (watch_add((int)pid, st, NULL) < 0) {
            fprintf(stderr, "mtop: -p: at most %d processes can be watched\n",
                    WATCH_MAX);
            return -1;
        }
    }
    watch_set_name(cfg->watch_name);
    if (batch && (cfg->watch_pids[0] || cfg->watch_name[0]))
        view_set_only_watched(1);
    return 0;
}

/* Load the configured rules into the guard. A bad rule is fatal, with
 * the rule shown, like a bad layout. */
static int setup_guard(const config_t *cfg)
{
    char err[256];
    int i;

    guard_set_dry_run(cfg->dry_run == CONFIG_ON);
    guard_set_interval(cfg->guard_interval);
    for (i = 0; i < cfg->nrules; i++)
        if (guard_add(cfg->rules[i], err, sizeof err) < 0) {
            fprintf(stderr, "mtop: rule '%s': %s\n", cfg->rules[i], err);
            return -1;
        }
    return 0;
}

/* --guard-list / --guard-stop PID */
static int guard_cli(int list, int stop_pid)
{
    char err[256];

    if (stop_pid) {
        if (guard_remote_stop(stop_pid, err, sizeof err) != 0) {
            fprintf(stderr, "mtop: --guard-stop: %s\n", err);
            return 1;
        }
        printf("stopped guard %d\n", stop_pid);
    }
    if (list) {
        static guard_remote_t g[16];
        int n = guard_remote_list(g, 16), i, j;

        if (n == 0)
            printf("no background guards in %s\n", guard_state_dir());
        for (i = 0; i < n; i++) {
            printf("guard %d, ttl %.0fs, %d rule%s\n", g[i].pid, g[i].ttl,
                   g[i].nrules, g[i].nrules == 1 ? "" : "s");
            for (j = 0; j < g[i].nrules; j++)
                printf("  rule = %s\n", g[i].rules[j]);
            if (g[i].last_log[0])
                printf("  last: %s\n", g[i].last_log);
        }
    }
    return 0;
}

static sysstats_t g_sysstats;
static int capture_error;
static long recorded;

static void collect(snapshot_t *snap)
{
    g_need = ui_needs() | timeline_needs();
    /* 'N' keeps the collector's own sort cheap (pids come in order);
     * the UI re-sorts by its column right after */
    snapshot_refresh_ex(snap, 'N', g_need & ~SYS_NEED_MASK);
    /* drop command lines of processes that are gone, before the UI asks
     * for the visible ones */
    cmdline_gc(snap->procs, snap->nprocs);
    cgroup_gc(snap->procs, snap->nprocs);
    /* samples for watched processes, before the view (which can filter on
     * the watch list) is rebuilt */
    watch_update(snap);
    /* system panels (disk, net, psi, temp, cgroups) and graph history:
     * read the sources requested by panels, graphs and history */
    sysstats_refresh(&g_sysstats, snap,
                     (g_need | hist_needs()) & SYS_NEED_MASK, mono());
    hist_push(snap, &g_sysstats);
    snap->sys = &g_sysstats;
    if (timeline_push(snap, mono()) < 0) {
        capture_error = 1;
        term_request_quit();
    }
    if (timeline_recording() && !capture_error)
        recorded++;
    ui_snapshot_ready(snap);
}

/*
 * One more --bench-draw pass with a filter, the command-line mode and/or
 * the tree view: the time to rebuild the view (and the tree: what a
 * keystroke in the filter costs) and to draw a frame by differences after
 * a refresh.
 */
static void bench_draw_mode(snapshot_t *snap, long frames, const char *label,
                            const char *filter, int cmdline, int tree)
{
    double view_ms = 0.0, draw_ms = 0.0, draw_max = 0.0;
    long i;

    for (i = 0; i < frames; i++) {
        double t0 = mono(), ms;

        ui_set_tree(NULL, tree);
        ui_set_filter(snap, filter, cmdline);
        view_ms += (mono() - t0) * 1000.0;
        collect(snap);
        t0 = mono();
        ui_draw(snap);
        ms = (mono() - t0) * 1000.0;
        draw_ms += ms;
        if (ms > draw_max)
            draw_max = ms;
    }
    printf("  %s: view rebuild %.3f ms, diff redraw mean %.3f ms, max %.3f ms\n",
           label, view_ms / (double)frames, draw_ms / (double)frames, draw_max);
}

/*
 * Time the interactive drawing at 200x60 without a terminal: full frames
 * (every row emitted) and steady frames (a new snapshot each time, only the
 * changed rows emitted). Collection is outside the timed part.
 */
static int run_bench_draw(long frames)
{
    snapshot_t snap;
    double full_ms = 0.0, full_max = 0.0, diff_ms = 0.0, diff_max = 0.0;
    size_t full_bytes = 0, diff_bytes = 0;
    struct rusage ru;
    long i;

    snapshot_init(&snap);
    ui_init(0, 200, 60);
    collect(&snap);
    ui_draw(&snap);                     /* warm-up: buffers reach size */
    for (i = 0; i < frames; i++) {
        double t0, ms;

        ui_invalidate();
        t0 = mono();
        ui_draw(&snap);
        ms = (mono() - t0) * 1000.0;
        full_ms += ms;
        if (ms > full_max)
            full_max = ms;
        full_bytes += ui_frame_bytes();
    }
    for (i = 0; i < frames; i++) {
        double t0, ms;

        collect(&snap);
        t0 = mono();
        ui_draw(&snap);
        ms = (mono() - t0) * 1000.0;
        diff_ms += ms;
        if (ms > diff_max)
            diff_max = ms;
        diff_bytes += ui_frame_bytes();
    }
    printf("bench-draw: %ld frames at 200x60, %zu processes\n", frames,
           snap.nprocs);
    printf("  full redraw: mean %.3f ms, max %.3f ms, %zu bytes/frame\n",
           full_ms / (double)frames, full_max, full_bytes / (size_t)frames);
    printf("  diff redraw: mean %.3f ms, max %.3f ms, %zu bytes/frame\n",
           diff_ms / (double)frames, diff_max, diff_bytes / (size_t)frames);
    bench_draw_mode(&snap, frames, "filter \"s\", names", "s", 0, 0);
    bench_draw_mode(&snap, frames, "filter \"s\", cmdline", "s", 1, 0);
    bench_draw_mode(&snap, frames, "no filter, cmdline", "", 1, 0);
    bench_draw_mode(&snap, frames, "tree view", "", 0, 1);
    ui_set_tree(NULL, 0);
    ui_set_filter(&snap, "", 0);
    {
        /* the guard strip with three rules (what a guard tick redraws) */
        static const char *const rules[] = {
            "name:mtop-bench-none rss > 1G for 5s -> notify",
            "user:root cpu > 400% for 30s -> notify",
            "system memavail < 1M for 2s -> notify",
        };
        char e[256];
        size_t k;

        guard_init();
        guard_set_dry_run(1);
        for (k = 0; k < sizeof rules / sizeof rules[0]; k++)
            if (guard_add(rules[k], e, sizeof e) < 0)
                printf("  guard rule '%s': %s\n", rules[k], e);
        bench_draw_mode(&snap, frames, "guard strip, 3 rules", "", 0, 0);
        guard_clear();
        guard_free();
    }
    /* the detail of mtop itself over the list (its procinfo refresh is
     * part of collect(), outside the timed draw) */
    ui_set_detail(&snap, (int)getpid());
    bench_draw_mode(&snap, frames, "detail open", "", 0, 0);
    ui_set_detail(&snap, 0);
    /* the setup screen (Layout tab) with the live layout next to it */
    setup_open();
    bench_draw_mode(&snap, frames, "setup screen open", "", 0, 0);
    setup_close();
    if (getrusage(RUSAGE_SELF, &ru) == 0)
        printf("  peak RSS: %ld kB\n", ru.ru_maxrss);
    ui_free();
    snapshot_free(&snap);
    cmdline_free();
    container_free();
    cgroup_free();
    sysstats_free(&g_sysstats);
    hist_free();
    user_cache_free();
    return 0;
}


/* The guard's "snapshot" action. */
static int save_snapshot(char *buf, size_t n)
{
    return capture_save(1, mono(), buf, n);
}

/*
 * History for the guards without a UI (--guard and D). A detached guard is
 * a fork, so it starts with the history of the UI it left.
 */
static double guard_delay;
static pid_t main_pid;

static double guard_sampler(double now)
{
    static snapshot_t snap;
    static double next;
    static int ready, off;

    if (!ready) {
        ready = 1;
        if (getpid() != main_pid)
            timeline_after_fork();
        else
            sysstats_init(&g_sysstats);
        snapshot_init(&snap);
    }
    if (off || !guard_wants_snapshot())
        return 0;
    if (now < next)
        return next;
    snapshot_refresh_ex(&snap, 'N', timeline_needs() & ~SYS_NEED_MASK);
    sysstats_refresh(&g_sysstats, &snap, timeline_needs() & SYS_NEED_MASK, mono());
    snap.sys = &g_sysstats;
    if (timeline_push(&snap, mono()) < 0)
        off = 1;                /* the rules must go on without history */
    return next = mono() + guard_delay;
}

static int finish_timeline(void)
{
    if (timeline_free() || capture_error) {
        fprintf(stderr, "mtop: history capture or recording I/O failed\n");
        return 2;
    }
    return 0;
}

int main(int argc, char **argv)
{
    enum {
        OPT_PROC_ROOT = 256, OPT_BENCH, OPT_BENCH_DRAW, OPT_CONFIG, OPT_COLORS,
        OPT_ASCII, OPT_NO_MOUSE, OPT_LAYOUT, OPT_COLUMNS, OPT_SORT, OPT_CMDLINE,
        OPT_HIDE_KTHREADS, OPT_TREE, OPT_WATCH_NAME, OPT_RULE, OPT_DRY_RUN,
        OPT_SYS_ROOT, OPT_JSON, OPT_CSV, OPT_GUARD_LOG,
        OPT_GUARD, OPT_GUARD_INTERVAL, OPT_TTL, OPT_GUARD_LIST, OPT_GUARD_STOP,
        OPT_PROFILE, OPT_LIST_PROFILES, OPT_HISTORY, OPT_RECORD, OPT_REPLAY, OPT_DIAGNOSE,
        OPT_EXIT_CODE, OPT_COMPARE
    };
    static const struct option long_opts[] = {
        { "diagnose", no_argument, NULL, OPT_DIAGNOSE },
        { "exit-code", no_argument, NULL, OPT_EXIT_CODE },
        { "compare", required_argument, NULL, OPT_COMPARE },
        { "history", required_argument, NULL, OPT_HISTORY },
        { "record", required_argument, NULL, OPT_RECORD },
        { "replay", required_argument, NULL, OPT_REPLAY },
        { "proc-root",  required_argument, NULL, OPT_PROC_ROOT  },
        { "sys-root",   required_argument, NULL, OPT_SYS_ROOT   },
        { "json",       no_argument,       NULL, OPT_JSON       },
        { "csv",        no_argument,       NULL, OPT_CSV        },
        { "guard-log",  required_argument, NULL, OPT_GUARD_LOG  },
        { "bench",      required_argument, NULL, OPT_BENCH      },
        { "bench-draw", required_argument, NULL, OPT_BENCH_DRAW },
        { "config",     required_argument, NULL, OPT_CONFIG     },
        { "profile",    required_argument, NULL, OPT_PROFILE    },
        { "list-profiles", no_argument,    NULL, OPT_LIST_PROFILES },
        { "colors",     required_argument, NULL, OPT_COLORS     },
        { "ascii",      no_argument,       NULL, OPT_ASCII      },
        { "no-mouse",   no_argument,       NULL, OPT_NO_MOUSE   },
        { "layout",     required_argument, NULL, OPT_LAYOUT     },
        { "columns",    required_argument, NULL, OPT_COLUMNS    },
        { "sort",       required_argument, NULL, OPT_SORT       },
        { "cmdline",    no_argument,       NULL, OPT_CMDLINE    },
        { "hide-kthreads", no_argument,    NULL, OPT_HIDE_KTHREADS },
        { "tree",       no_argument,       NULL, OPT_TREE       },
        { "threads",    no_argument,       NULL, 'H'            },
        { "pid",        required_argument, NULL, 'p'            },
        { "watch-name", required_argument, NULL, OPT_WATCH_NAME },
        { "rule",       required_argument, NULL, OPT_RULE       },
        { "dry-run",    no_argument,       NULL, OPT_DRY_RUN    },
        { "guard",      no_argument,       NULL, OPT_GUARD      },
        { "guard-interval", required_argument, NULL, OPT_GUARD_INTERVAL },
        { "ttl",        required_argument, NULL, OPT_TTL        },
        { "guard-list", no_argument,       NULL, OPT_GUARD_LIST },
        { "guard-stop", required_argument, NULL, OPT_GUARD_STOP },
        { "help",      no_argument,       NULL, 'h'           },
        { "version",   no_argument,       NULL, 'V'           },
        { NULL, 0, NULL, 0 }
    };
    const char *proc_root_arg = NULL, *sys_root_arg = NULL;
    const char *guard_log_path = NULL;
    const char *record = NULL, *replay = NULL, *compare_a = NULL;
    int minutes = 5, diagnostic = 0, exit_code = 0;
    unsigned long alerts = 0;
    int out_fmt = 0;            /* 0 text, 'j' JSON, 'c' CSV */
    FILE *guard_log = NULL;
    const char *opt_config = NULL, *opt_colors = NULL, *opt_layout = NULL;
    const char *opt_columns = NULL, *opt_sort = NULL, *opt_delay = NULL;
    const char *opt_user = NULL, *opt_watch_name = NULL;
    const char *opt_profile = NULL;
    int opt_list_profiles = 0;
    char opt_pids[256] = "";
    int opt_tree = 0, opt_threads = 0;
    const char *opt_rules[CONFIG_RULES_MAX];
    int n_opt_rules = 0, opt_dry_run = 0, opt_guard = 0, opt_guard_list = 0;
    const char *opt_guard_interval = NULL, *opt_ttl = NULL;
    long opt_guard_stop = 0;
    char **child_argv = NULL;
    int opt_ascii = 0, opt_no_mouse = 0, opt_cmdline = 0, opt_hide_kthreads = 0;
    int seen_csv = 0;
    long bench_frames = 0, bench_draw = 0;
    int bench_given = 0;
    char err[2048];
    config_t cfg;
    double delay;
    long max_iter = -1;
    int batch = 0, opt;
    snapshot_t snap;

    while ((opt = getopt_long(argc, argv, "bd:n:u:p:HhV", long_opts, NULL)) != -1) {
        switch (opt) {
        case OPT_DIAGNOSE: diagnostic = batch = 1; break;
        case OPT_EXIT_CODE: exit_code = 1; break;
        case OPT_HISTORY: {
            char *end;
            long value = strtol(optarg, &end, 10);
            if (end == optarg || *end || value < 0 || value > 60) {
                fprintf(stderr, "mtop: --history expects 0 to 60 minutes\n");
                return 1;
            }
            minutes = (int)value;
            break;
        }
        case OPT_RECORD: record = optarg; break;
        case OPT_REPLAY: replay = optarg; break;
        case OPT_COMPARE: compare_a = optarg; break;
        case 'b': batch = 1; break;
        case 'd': opt_delay = optarg; break;
        case 'n': max_iter = atol(optarg); break;
        case 'u': opt_user = optarg; break;
        case 'p':
            /* -p can be repeated: -p 1 -p 2 is -p 1,2 */
            if (opt_pids[0] && strlen(opt_pids) + 1 < sizeof opt_pids)
                strcat(opt_pids, ",");
            strncat(opt_pids, optarg, sizeof opt_pids - strlen(opt_pids) - 1);
            break;
        case OPT_TREE: opt_tree = 1; break;
        case 'H': opt_threads = 1; break;
        case OPT_WATCH_NAME: opt_watch_name = optarg; break;
        case OPT_RULE:
            if (n_opt_rules >= CONFIG_RULES_MAX) {
                fprintf(stderr, "mtop: --rule: at most %d rules\n",
                        CONFIG_RULES_MAX);
                return 1;
            }
            opt_rules[n_opt_rules++] = optarg;
            break;
        case OPT_DRY_RUN: opt_dry_run = 1; break;
        case OPT_GUARD: opt_guard = 1; break;
        case OPT_GUARD_INTERVAL: opt_guard_interval = optarg; break;
        case OPT_TTL: opt_ttl = optarg; break;
        case OPT_GUARD_LIST: opt_guard_list = 1; break;
        case OPT_GUARD_STOP:
            opt_guard_stop = atol(optarg);
            if (opt_guard_stop <= 0) {
                fprintf(stderr, "mtop: --guard-stop: bad PID '%s'\n", optarg);
                return 1;
            }
            break;
        case 'h': usage(stdout); return 0;
        case 'V': printf("mtop %s\n", VERSION); return 0;
        case OPT_PROC_ROOT: proc_root_arg = optarg; break;
        case OPT_SYS_ROOT: sys_root_arg = optarg; break;
        case OPT_JSON: out_fmt = 'j'; break;
        case OPT_CSV: out_fmt = 'c'; seen_csv = 1; break;
        case OPT_GUARD_LOG: guard_log_path = optarg; break;
        case OPT_BENCH: bench_frames = atol(optarg); bench_given = 1; break;
        case OPT_BENCH_DRAW: bench_draw = atol(optarg); break;
        case OPT_CONFIG: opt_config = optarg; break;
        case OPT_PROFILE: opt_profile = optarg; break;
        case OPT_LIST_PROFILES: opt_list_profiles = 1; break;
        case OPT_COLORS: opt_colors = optarg; break;
        case OPT_ASCII: opt_ascii = 1; break;
        case OPT_NO_MOUSE: opt_no_mouse = 1; break;
        case OPT_LAYOUT: opt_layout = optarg; break;
        case OPT_COLUMNS: opt_columns = optarg; break;
        case OPT_SORT: opt_sort = optarg; break;
        case OPT_CMDLINE: opt_cmdline = 1; break;
        case OPT_HIDE_KTHREADS: opt_hide_kthreads = 1; break;
        default: usage(stderr); return 1;
        }
    }
    /* Compare runs before any configuration is loaded, so mtoprc cannot
     * break or change it. B is the only remaining positional argument. */
    if (compare_a) {
        int bad = record || replay || diagnostic || exit_code || seen_csv ||
            opt_guard || opt_guard_list || opt_guard_stop || guard_log_path ||
            n_opt_rules || opt_dry_run || opt_guard_interval || opt_ttl ||
            bench_given || bench_draw || opt_list_profiles ||
            max_iter != -1 || opt_delay || opt_user || opt_pids[0] ||
            opt_watch_name || opt_tree || opt_threads || opt_cmdline ||
            opt_hide_kthreads || opt_profile || opt_layout || opt_columns ||
            opt_sort || proc_root_arg || sys_root_arg;

        if (bad) {
            fprintf(stderr,
                    "mtop: --compare cannot be combined with recording, replay, "
                    "guard, CSV, benchmark, sampling or watch options\n");
            return 1;
        }
        if (optind >= argc) {
            fprintf(stderr, "mtop: --compare needs a second recording (B)\n");
            return 1;
        }
        if (argc - optind > 1) {
            fprintf(stderr, "mtop: --compare takes exactly two recordings\n");
            return 1;
        }
        return compare_recordings(compare_a, argv[optind], out_fmt == 'j');
    }
    /* anything left is the command of a watched test (mtop ... -- CMD) */
    if (optind < argc)
        child_argv = &argv[optind];
    if (exit_code && !diagnostic) {
        fprintf(stderr, "mtop: --exit-code only works with --diagnose\n");
        return 1;
    }
    if (diagnostic && (out_fmt == 'c' || (!replay && !minutes) || opt_guard || child_argv ||
                       opt_guard_list || opt_guard_stop || bench_given || bench_draw ||
                       opt_list_profiles || n_opt_rules || guard_log_path)) {
        fprintf(stderr, "mtop: --diagnose needs history and cannot run with other output or guard modes\n");
        return 1;
    }
    if ((replay && (record || child_argv || n_opt_rules || guard_log_path ||
                    (out_fmt && !diagnostic))) ||
        ((record || replay) && (opt_guard || opt_guard_list || opt_guard_stop ||
                                bench_given || bench_draw || opt_list_profiles))) {
        fprintf(stderr, "mtop: incompatible recording or replay options\n");
        return 1;
    }
    if (opt_list_profiles) {
        char names[PROFILE_LIST_MAX][PROFILE_NAME_MAX];
        int n = profile_list(names, PROFILE_LIST_MAX), i;

        for (i = 0; i < n; i++)
            printf("%s\n", names[i]);
        return 0;
    }
    if (proc_root_arg)
        proc_root_set(proc_root_arg);
    if (!sys_root_arg)
        sys_root_arg = getenv("MTOP_SYS_ROOT");
    if (sys_root_arg && *sys_root_arg)
        sys_root_set(sys_root_arg);

    /*
     * Precedence: defaults < mtoprc < profile < command line. A profile
     * named on the command line wins, including "" (none); otherwise the
     * "profile = NAME" key of mtoprc selects it. Every command-line setting
     * is applied on top, in a fixed order that does not depend on argv order.
     */
    config_defaults(&cfg);
    if (opt_profile) {
        if (profile_load(&cfg, opt_config, opt_profile, err, sizeof err) != 0) {
            fprintf(stderr, "mtop: %s\n", err);
            return 1;
        }
        profile_set_active(opt_profile);
    } else {
        if (profile_load(&cfg, opt_config, NULL, err, sizeof err) != 0) {
            fprintf(stderr, "mtop: %s\n", err);
            return 1;
        }
        if (cfg.profile[0]) {
            /* profile_load() resets cfg first: pass a copy of the name */
            char pname[sizeof cfg.profile];

            memcpy(pname, cfg.profile, sizeof pname);
            if (profile_load(&cfg, opt_config, pname, err,
                             sizeof err) != 0) {
                fprintf(stderr, "mtop: %s\n", err);
                return 1;
            }
            profile_set_active(pname);
        } else {
            profile_set_active("");
        }
    }
    if ((opt_colors && apply_opt(&cfg, "--colors", "colors", opt_colors) != 0) ||
        (opt_layout && apply_opt(&cfg, "--layout", "layout", opt_layout) != 0) ||
        (opt_columns && apply_opt(&cfg, "--columns", "columns", opt_columns) != 0) ||
        (opt_sort && apply_opt(&cfg, "--sort", "sort", opt_sort) != 0) ||
        (opt_user && apply_opt(&cfg, "-u", "user", opt_user) != 0) ||
        (opt_cmdline && apply_opt(&cfg, "--cmdline", "cmdline", "on") != 0) ||
        (opt_hide_kthreads &&
         apply_opt(&cfg, "--hide-kthreads", "hide_kthreads", "on") != 0) ||
        (opt_tree && apply_opt(&cfg, "--tree", "tree", "on") != 0) ||
        (opt_threads && apply_opt(&cfg, "-H", "threads", "on") != 0) ||
        (opt_pids[0] && apply_opt(&cfg, "-p", "watch_pids", opt_pids) != 0) ||
        (opt_watch_name &&
         apply_opt(&cfg, "--watch-name", "watch_name", opt_watch_name) != 0) ||
        (opt_dry_run && apply_opt(&cfg, "--dry-run", "dry_run", "on") != 0) ||
        (opt_guard_interval && apply_opt(&cfg, "--guard-interval",
                                         "guard_interval", opt_guard_interval) != 0) ||
        (opt_ttl && apply_opt(&cfg, "--ttl", "guard_ttl", opt_ttl) != 0) ||
        (opt_delay && apply_opt(&cfg, "-d", "delay", opt_delay) != 0) ||
        (opt_ascii && apply_opt(&cfg, "--ascii", "ascii", "on") != 0) ||
        (opt_no_mouse && apply_opt(&cfg, "--no-mouse", "mouse", "off") != 0))
        return 1;

    for (int i = 0; i < cfg.nalerts; i++)
        if (diagnosis_set(cfg.alerts[i].name, cfg.alerts[i].value, err, sizeof err)) {
            fprintf(stderr, "mtop: %s\n", err);
            return 1;
        }

    delay = guard_delay = cfg.delay;
    main_pid = getpid();
    if (!isatty(STDOUT_FILENO) && bench_draw <= 0)
        batch = 1;
    if (out_fmt)
        batch = 1;
    if (record && (max_iter == 0 || max_iter < -1)) {
        fprintf(stderr, "mtop: recording needs a positive frame count\n");
        return 1;
    }
    if (batch && max_iter < 0)
        max_iter = 1;

    sysconst_init();

    if (bench_given) {
        if (bench_frames <= 0) {
            fprintf(stderr, "mtop: --bench needs a frame count greater than zero\n");
            return 1;
        }
        return run_bench(bench_frames);
    }

    /* configuration errors are reported before the screen is touched */
    ui_set_config_file(opt_config);
    /* a profile switch at run time keeps what describes the terminal */
    if (opt_colors)
        ui_keep_cli_setting("colors", opt_colors);
    if (opt_ascii)
        ui_keep_cli_setting("ascii", "on");
    if (opt_no_mouse)
        ui_keep_cli_setting("mouse", "off");
    if (ui_configure(&cfg, batch && bench_draw <= 0, err, sizeof err) < 0) {
        fprintf(stderr, "mtop: %s\n", err);
        return 2;
    }
    if (bench_draw > 0)
        return run_bench_draw(bench_draw);
    if (!replay && setup_watch(&cfg, batch) != 0)
        return 2;

    /* guard: management commands, rules, launched test, headless mode */
    guard_init();
    guard_set_snapshot_fn(save_snapshot);
    guard_set_sampler(guard_sampler);
    if (opt_guard_list || opt_guard_stop)
        return guard_cli(opt_guard_list, (int)opt_guard_stop);
    {
        int i;

        for (i = 0; i < n_opt_rules; i++)
            if (apply_opt(&cfg, "--rule", "rule", opt_rules[i]) != 0)
                return 1;
        if (!replay && !diagnostic && setup_guard(&cfg) != 0)
            return 2;
    }
    if (guard_log_path) {
        if (strcmp(guard_log_path, "-") == 0) {
            guard_log = stdout;
        } else {
            int lfd = open(guard_log_path,
                           O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW |
                               O_CLOEXEC, 0600);

            if (lfd < 0) {
                if (errno == ELOOP)
                    fprintf(stderr,
                            "mtop: --guard-log: %s: is a symbolic link "
                            "(refusing to follow it)\n", guard_log_path);
                else
                    fprintf(stderr, "mtop: --guard-log: %s: %s\n",
                            guard_log_path, strerror(errno));
                return 2;
            }
            guard_log = fdopen(lfd, "a");
            if (!guard_log) {
                fprintf(stderr, "mtop: --guard-log: %s: %s\n",
                        guard_log_path, strerror(errno));
                close(lfd);
                return 2;
            }
        }
        guard_set_json_log(guard_log);
    }
    if (timeline_init(batch && !diagnostic && !guard_wants_snapshot() ? 0 : minutes, record, replay))
        return 2;
    if (batch && replay) {
        int rc;

        if (diagnostic)
            alerts = timeline_diagnose(out_fmt == 'j');
        else
            timeline_print();
        rc = timeline_free();
        return rc ? rc : exit_code && alerts ? 3 : 0;
    }
    if (child_argv) {
        int cpid = guard_spawn(child_argv, err, sizeof err);

        if (cpid < 0) {
            fprintf(stderr, "mtop: %s: %s\n", child_argv[0], err);
            return 2;
        }
        watch_add(cpid, proc_starttime(cpid), NULL);
    }
    if (opt_guard) {
        int rc;

        if (guard_count() == 0 && !guard_child_pid()) {
            fprintf(stderr, "mtop: --guard needs at least one rule or a command\n");
            return 1;
        }
        rc = guard_run_headless(cfg.guard_ttl);
        timeline_free();
        guard_free();
        watch_free();
        return rc;
    }

    snapshot_init(&snap);
    sysstats_init(&g_sysstats);

    if (batch) {
        long i;

        ui_init(1, 200, 24);
        for (i = 0; i < max_iter; i++) {
            collect(&snap);
            if (capture_error)
                break;
            if (guard_count() > 0) {
                char line[GUARD_LINE_MAX];

                guard_tick(mono());
                while (guard_take_event(line, sizeof line))
                    fprintf(stderr, "mtop: guard: %s\n", line);
            }
            if (diagnostic) {
                alerts += timeline_diagnose(out_fmt == 'j');
            } else if (out_fmt == 'j') {
                output_json(stdout, &snap);
                fflush(stdout);
            } else if (out_fmt == 'c') {
                output_csv(stdout, &snap, i == 0);
                fflush(stdout);
            } else {
                ui_draw(&snap);
                ui_render();
            }
            if (i + 1 < max_iter)
                sleep_secs(delay);
        }
        ui_free();
        snapshot_free(&snap);
        watch_free();
        cmdline_free();
    container_free();
    cgroup_free();
    sysstats_free(&g_sysstats);
    hist_free();
        user_cache_free();
        i = finish_timeline();
        return i ? (int)i : exit_code && alerts ? 3 : 0;
    }

    term_install_signals();
    term_setup();
    {
        term_size_t sz;
        term_get_size(&sz);
        ui_init(0, sz.cols, sz.rows);
    }

    if (!replay)
        collect(&snap);

    {
        double next_refresh = mono() + delay;
        double resize_first = 0.0, resize_last = 0.0;
        int resize_pending = 0;
        int dirty = 1;
        double last_draw = 0.0;

        while (!term_should_quit()) {
            struct pollfd pfd[2 + GUARD_RULES_MAX];
            int guard_fds[GUARD_RULES_MAX];
            int nfds = 1, base_nfds, ngfds, timeout, pr, guard_ready = 0;
            double now = mono(), wait;

            pfd[0].fd = STDIN_FILENO;
            pfd[0].events = POLLIN;
            pfd[0].revents = 0;
            if (term_wakeup_fd() >= 0) {
                pfd[1].fd = term_wakeup_fd();
                pfd[1].events = POLLIN;
                pfd[1].revents = 0;
                nfds = 2;
            }
            /* Kernel PSI triggers from the guard; the set changes with the
             * rules, so ask again before every poll. */
            base_nfds = nfds;
            ngfds = guard_poll_fds(guard_fds, GUARD_RULES_MAX);
            for (int i = 0; i < ngfds; i++) {
                pfd[nfds].fd = guard_fds[i];
                pfd[nfds].events = POLLPRI;
                pfd[nfds].revents = 0;
                nfds++;
            }

            wait = next_refresh - now;
            /* paused: no refresh is due (next_refresh may be long past,
             * which used to make poll() spin with a zero timeout); only
             * input, signals and the deadlines below wake us up */
            if (replay || ui_is_paused())
                wait = 60.0;
            if (timeline_due() && timeline_due() - now < wait)
                wait = timeline_due() - now;
            if (resize_pending) {
                double due = resize_last + RESIZE_QUIET;
                if (resize_first + RESIZE_MAX < due)
                    due = resize_first + RESIZE_MAX;
                if (due - now < wait)
                    wait = due - now;
            }
            {
                double due = ui_redraw_due();       /* message expiry */

                if (due > last_draw && due - now < wait)
                    wait = due > now ? due - now : 0.0;
            }
            {
                double due = ui_guard_due();        /* guard tick */

                if (due > 0.0 && due - now < wait)
                    wait = due > now ? due - now : 0.0;
            }
            if (dirty)
                wait = 0.0;             /* first frame: draw right away */
            /* round up so a sub-millisecond wait does not spin */
            timeout = wait <= 0.0 ? 0 : (int)(wait * 1000.0) + 1;

            pr = poll(pfd, (nfds_t)nfds, timeout);
            if (pr > 0)
                for (int i = base_nfds; i < nfds; i++)
                    if (pfd[i].revents) { guard_ready = 1; break; }
            if (guard_ready) {
                guard_kick();
                ui_guard_kick();
            }
            if (pr > 0 && base_nfds >= 2 && pfd[1].revents)
                term_drain_wakeup();
            if (pr > 0 && pfd[0].revents) {
                int req = 0, eof = 0;

                /* one read may bring several keys (paste, wheel bursts):
                 * handle them all, then draw once */
                do {
                    int key = term_read_key();

                    if (key == KEY_EOF) {       /* terminal closed */
                        eof = 1;
                        break;
                    }
                    if (key != KEY_NONE) {
                        req |= ui_handle_key(&snap, key, &delay);
                        if (req & UI_REQ_RESORT) {
                            ui_resort(&snap);
                            req &= ~UI_REQ_RESORT;
                        }
                        dirty = 1;
                    }
                } while (term_input_pending() && !term_should_quit());
                if (eof) {
                    term_request_quit();
                    break;
                }
                if (!replay && (req & UI_REQ_REFRESH)) {
                    collect(&snap);
                    next_refresh = mono() + delay;
                }
            }
            if (term_should_quit())
                break;

            /* Ctrl-Z or SIGTSTP: give the terminal back and stop */
            if (term_take_suspend()) {
                term_suspend();             /* returns after SIGCONT */
                resize_pending = 1;
                resize_first = resize_last = 0.0;   /* due right now */
                ui_invalidate();
            }
            /* SIGCONT after an external SIGSTOP: take the terminal back */
            if (term_take_cont()) {
                term_resume();
                resize_pending = 1;
                resize_first = resize_last = 0.0;
                ui_invalidate();
            }

            /* coalesce SIGWINCH bursts (see RESIZE_QUIET / RESIZE_MAX) */
            if (term_take_winch()) {
                now = mono();
                if (!resize_pending)
                    resize_first = now;
                resize_last = now;
                resize_pending = 1;
            }
            now = mono();
            if (resize_pending &&
                (now - resize_last >= RESIZE_QUIET ||
                 now - resize_first >= RESIZE_MAX)) {
                term_size_t sz;

                term_get_size(&sz);
                ui_set_size(sz.cols, sz.rows);
                resize_pending = 0;
                dirty = 1;
                /* a wider screen may show a column whose data (SHR) was
                 * not collected yet */
                if (!replay && (ui_needs() & ~g_need))
                    collect(&snap);
            }

            {
                double due = ui_redraw_due();

                if (due > last_draw && now >= due)
                    dirty = 1;
            }
            /* the guard runs at its own pace, paused or not */
            {
                double due = ui_guard_due();

                if (due > 0.0 && now >= due && ui_guard_tick(now))
                    dirty = 1;
            }
            if (timeline_tick(now))
                dirty = 1;
            if (!replay && !ui_is_paused() && now >= next_refresh) {
                collect(&snap);
                next_refresh = now + delay;
                dirty = 1;
            }

            if (record && max_iter > 0 && recorded >= max_iter)
                term_request_quit();
            if (dirty) {
                ui_draw(&snap);
                if (ui_render() < 0) {          /* terminal gone */
                    term_request_quit();
                    break;
                }
                dirty = 0;
                last_draw = mono();
            }
        }
    }

    term_restore();
    ui_free();
    snapshot_free(&snap);
    cmdline_free();
    container_free();
    cgroup_free();
    sysstats_free(&g_sysstats);
    hist_free();
    guard_free();
    watch_free();
    user_cache_free();
    term_exit_for_signal();     /* re-raise SIGINT/SIGTERM/SIGHUP if any */
    return finish_timeline();
}
