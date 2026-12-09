/*
 * main.c - command line, startup and the batch/interactive loops.
 */
#define _GNU_SOURCE

#include <getopt.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#include "config.h"
#include "snapshot.h"
#include "term.h"
#include "ui.h"
#include "util.h"

#define VERSION "0.3-dev"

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
        "usage: mtop [-b] [-d seconds] [-n iterations] [--proc-root DIR]\n"
        "            [--layout EXPR] [--columns LIST] [--sort COLUMN]\n"
        "            [--colors none|8|16|256|true] [--ascii]\n"
        "            [--bench N] [--bench-draw N]\n"
        "\n"
        "  -b   batch mode, plain text (default when stdout is not a tty)\n"
        "  -d   refresh delay in seconds (default 2.0)\n"
        "  -n   stop after N frames (default: run until quit)\n"
        "  --proc-root DIR  read all process data from DIR (default /proc)\n"
        "                   (MTOP_PROC_ROOT sets the same root)\n"
        "  --layout EXPR    panel layout, e.g. \"vsplit(40%%, hsplit(50%%, cpu, topmem), procs)\"\n"
        "  --columns LIST   process columns, e.g. \"pid user cpu mem res state time command\"\n"
        "  --sort COLUMN    sort column (pid user pri ni virt res shr state cpu mem\n"
        "                   time command)\n"
        "  --colors LEVEL   force the colour depth instead of detecting it\n"
        "  --ascii          ASCII lines and bars instead of UTF-8\n"
        "  --bench N        time N refreshes with SHR and N without, no drawing\n"
        "  --bench-draw N   time N frames drawn at 200x60 (nothing is written)\n"
        "  -h   this help\n"
        "  -V   version\n");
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

static void collect(snapshot_t *snap)
{
    g_need = ui_needs();
    /* 'N' keeps the collector's own sort cheap (pids come in order);
     * the UI re-sorts by its column right after */
    snapshot_refresh_ex(snap, 'N', g_need);
    ui_snapshot_ready(snap);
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
    if (getrusage(RUSAGE_SELF, &ru) == 0)
        printf("  peak RSS: %ld kB\n", ru.ru_maxrss);
    ui_free();
    snapshot_free(&snap);
    user_cache_free();
    return 0;
}

static int parse_colors(const char *v, int *out)
{
    if (strcmp(v, "none") == 0 || strcmp(v, "0") == 0) *out = CONFIG_COLOR_NONE;
    else if (strcmp(v, "8") == 0) *out = CONFIG_COLOR_8;
    else if (strcmp(v, "16") == 0) *out = CONFIG_COLOR_16;
    else if (strcmp(v, "256") == 0) *out = CONFIG_COLOR_256;
    else if (strcmp(v, "true") == 0 || strcmp(v, "24bit") == 0)
        *out = CONFIG_COLOR_TRUE;
    else if (strcmp(v, "auto") == 0) *out = CONFIG_COLOR_AUTO;
    else return -1;
    return 0;
}

int main(int argc, char **argv)
{
    enum { OPT_PROC_ROOT = 256, OPT_BENCH, OPT_BENCH_DRAW, OPT_LAYOUT,
           OPT_COLUMNS, OPT_SORT, OPT_COLORS, OPT_ASCII };
    static const struct option long_opts[] = {
        { "proc-root", required_argument, NULL, OPT_PROC_ROOT },
        { "bench",     required_argument, NULL, OPT_BENCH     },
        { "bench-draw", required_argument, NULL, OPT_BENCH_DRAW },
        { "layout",    required_argument, NULL, OPT_LAYOUT    },
        { "columns",   required_argument, NULL, OPT_COLUMNS   },
        { "sort",      required_argument, NULL, OPT_SORT      },
        { "colors",    required_argument, NULL, OPT_COLORS    },
        { "ascii",     no_argument,       NULL, OPT_ASCII     },
        { "help",      no_argument,       NULL, 'h'           },
        { "version",   no_argument,       NULL, 'V'           },
        { NULL, 0, NULL, 0 }
    };
    const char *proc_root_arg = NULL;
    long bench_frames = 0, bench_draw = 0;
    int bench_given = 0;
    char err[2048];
    config_t cfg;
    double delay = 2.0;
    long max_iter = -1;
    int batch = 0, opt;
    snapshot_t snap;

    /* phase 1: ui receives &cfg */
    config_defaults(&cfg);

    while ((opt = getopt_long(argc, argv, "bd:n:hV", long_opts, NULL)) != -1) {
        switch (opt) {
        case 'b': batch = 1; break;
        case 'd': delay = atof(optarg); break;
        case 'n': max_iter = atol(optarg); break;
        case 'h': usage(stdout); return 0;
        case 'V': printf("mtop %s\n", VERSION); return 0;
        case OPT_PROC_ROOT: proc_root_arg = optarg; break;
        case OPT_BENCH: bench_frames = atol(optarg); bench_given = 1; break;
        case OPT_BENCH_DRAW: bench_draw = atol(optarg); break;
        case OPT_LAYOUT:
            snprintf(cfg.layout, sizeof cfg.layout, "%s", optarg);
            break;
        case OPT_COLUMNS:
            snprintf(cfg.columns, sizeof cfg.columns, "%s", optarg);
            break;
        case OPT_SORT:
            snprintf(cfg.sort, sizeof cfg.sort, "%s", optarg);
            break;
        case OPT_COLORS:
            if (parse_colors(optarg, &cfg.colors) < 0) {
                fprintf(stderr, "mtop: --colors: expected none, 8, 16, 256, "
                        "true or auto\n");
                return 2;
            }
            break;
        case OPT_ASCII: cfg.ascii = CONFIG_ON; break;
        default: usage(stderr); return 1;
        }
    }
    if (proc_root_arg)
        proc_root_set(proc_root_arg);
    if (delay < 0.1)
        delay = 0.1;
    cfg.delay = delay;
    if (!isatty(STDOUT_FILENO) && bench_draw <= 0)
        batch = 1;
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
    if (ui_configure(&cfg, batch && bench_draw <= 0, err, sizeof err) < 0) {
        fprintf(stderr, "mtop: %s\n", err);
        return 2;
    }
    if (bench_draw > 0)
        return run_bench_draw(bench_draw);

    snapshot_init(&snap);

    if (batch) {
        long i;

        ui_init(1, 200, 24);
        for (i = 0; i < max_iter; i++) {
            collect(&snap);
            ui_draw(&snap);
            ui_render();
            if (i + 1 < max_iter)
                sleep_secs(delay);
        }
        ui_free();
        snapshot_free(&snap);
        user_cache_free();
        return 0;
    }

    term_install_signals();
    term_setup();
    {
        term_size_t sz;
        term_get_size(&sz);
        ui_init(0, sz.cols, sz.rows);
    }

    collect(&snap);

    {
        double next_refresh = mono() + delay;
        double resize_first = 0.0, resize_last = 0.0;
        int resize_pending = 0;
        int dirty = 1;

        while (!term_should_quit()) {
            struct pollfd pfd[2];
            int nfds = 1, timeout, pr;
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

            wait = next_refresh - now;
            if (ui_is_paused() && wait > 0.2)
                wait = 0.2;
            if (resize_pending) {
                double due = resize_last + RESIZE_QUIET;
                if (resize_first + RESIZE_MAX < due)
                    due = resize_first + RESIZE_MAX;
                if (due - now < wait)
                    wait = due - now;
            }
            if (dirty)
                wait = 0.0;             /* first frame: draw right away */
            /* round up so a sub-millisecond wait does not spin */
            timeout = wait <= 0.0 ? 0 : (int)(wait * 1000.0) + 1;

            pr = poll(pfd, (nfds_t)nfds, timeout);
            if (pr > 0 && nfds == 2 && pfd[1].revents)
                term_drain_wakeup();
            if (pr > 0 && pfd[0].revents) {
                int key = term_read_key();

                if (key == KEY_EOF) {           /* terminal closed */
                    term_request_quit();
                    break;
                }
                if (key != KEY_NONE) {
                    int req = ui_handle_key(&snap, key, &delay);

                    if (req & UI_REQ_REFRESH)
                        collect(&snap);
                    else if (req & UI_REQ_RESORT)
                        ui_resort(&snap);
                    dirty = 1;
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
                if (ui_needs() & ~g_need)
                    collect(&snap);
            }

            if (!ui_is_paused() && now >= next_refresh) {
                collect(&snap);
                next_refresh = now + delay;
                dirty = 1;
            }

            if (dirty) {
                ui_draw(&snap);
                if (ui_render() < 0) {          /* terminal gone */
                    term_request_quit();
                    break;
                }
                dirty = 0;
            }
        }
    }

    term_restore();
    ui_free();
    snapshot_free(&snap);
    user_cache_free();
    term_exit_for_signal();     /* re-raise SIGINT/SIGTERM/SIGHUP if any */
    return 0;
}
