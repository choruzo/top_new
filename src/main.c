/*
 * main.c - command line, startup and the batch/interactive loops.
 */
#define _GNU_SOURCE

#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#include "snapshot.h"
#include "term.h"
#include "ui.h"
#include "util.h"

#define VERSION "0.1"

static void usage(FILE *out)
{
    fprintf(out,
        "usage: mtop [-b] [-d seconds] [-n iterations]\n"
        "\n"
        "  -b   batch mode, plain text (default when stdout is not a tty)\n"
        "  -d   refresh delay in seconds (default 2.0)\n"
        "  -n   stop after N frames (default: run until quit)\n"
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

int main(int argc, char **argv)
{
    double delay = 2.0;
    long max_iter = -1;
    int batch = 0, opt;
    snapshot_t snap;

    while ((opt = getopt(argc, argv, "bd:n:hV")) != -1) {
        switch (opt) {
        case 'b': batch = 1; break;
        case 'd': delay = atof(optarg); break;
        case 'n': max_iter = atol(optarg); break;
        case 'h': usage(stdout); return 0;
        case 'V': printf("mtop %s\n", VERSION); return 0;
        default: usage(stderr); return 1;
        }
    }
    if (delay < 0.1)
        delay = 0.1;
    if (!isatty(STDOUT_FILENO))
        batch = 1;
    if (batch && max_iter < 0)
        max_iter = 1;

    sysconst_init();
    snapshot_init(&snap);

    if (batch) {
        long i;

        ui_init(1, 200, 24);
        for (i = 0; i < max_iter; i++) {
            snapshot_refresh(&snap, ui_sort_key());
            ui_ensure_selection(&snap);
            ui_draw(&snap);
            ui_render();
            if (i + 1 < max_iter)
                sleep_secs(delay);
        }
        snapshot_free(&snap);
        return 0;
    }

    term_install_signals();
    term_setup();
    {
        term_size_t sz;
        term_get_size(&sz);
        ui_init(0, sz.cols, sz.rows);
    }

    snapshot_refresh(&snap, ui_sort_key());
    ui_ensure_selection(&snap);

    {
        double next_refresh = mono() + delay;
        int dirty = 1;

        while (!term_should_quit()) {
            struct pollfd pfd = { STDIN_FILENO, POLLIN, 0 };
            double now, wait;
            int timeout, pr;

            wait = next_refresh - mono();
            timeout = (int)(wait * 1000.0);
            if (timeout < 0)
                timeout = 0;
            if (ui_is_paused() && timeout > 200)
                timeout = 200;

            pr = poll(&pfd, 1, timeout);
            if (pr > 0) {
                int key = term_read_key();
                int req;

                if (key < 0) {
                    term_request_quit();
                    break;
                }
                req = ui_handle_key(&snap, key, &delay);
                if (req & UI_REQ_REFRESH) {
                    snapshot_refresh(&snap, ui_sort_key());
                    ui_ensure_selection(&snap);
                }
                if (req & UI_REQ_RESORT) {
                    snapshot_sort(&snap, ui_sort_key());
                    ui_ensure_selection(&snap);
                }
                dirty = 1;
            }
            if (term_take_winch()) {
                term_size_t sz;
                term_get_size(&sz);
                ui_set_size(sz.cols, sz.rows);
                dirty = 1;
            }

            now = mono();
            if (!ui_is_paused() && now >= next_refresh) {
                snapshot_refresh(&snap, ui_sort_key());
                ui_ensure_selection(&snap);
                next_refresh = now + delay;
                dirty = 1;
            }

            if (dirty) {
                ui_draw(&snap);
                ui_render();
                dirty = 0;
            }
        }
    }

    term_restore();
    snapshot_free(&snap);
    return 0;
}
