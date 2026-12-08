/*
 * term.c - raw mode, alternate screen, window size, key decoding and the
 * two signal flags.
 */
#define _GNU_SOURCE

#include "term.h"

#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>
#include <sys/ioctl.h>

static struct termios g_orig_tio;
static int g_raw_on, g_alt_on;
static int g_cols = 80, g_rows = 24;
static volatile sig_atomic_t g_winch, g_quit;

static void on_winch(int sig) { (void)sig; g_winch = 1; }
static void on_term(int sig)  { (void)sig; g_quit = 1; }

void term_install_signals(void)
{
    struct sigaction sa;

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_winch;
    sigaction(SIGWINCH, &sa, NULL);
    sa.sa_handler = on_term;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
}

void term_restore(void)
{
    if (g_raw_on) {
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &g_orig_tio);
        g_raw_on = 0;
    }
    if (g_alt_on) {
        fputs("\x1b[?1049l", stdout);
        g_alt_on = 0;
    }
    fputs("\x1b[?25h", stdout);
    fflush(stdout);
}

void term_setup(void)
{
    struct termios t;

    tcgetattr(STDIN_FILENO, &g_orig_tio);
    t = g_orig_tio;
    t.c_lflag &= ~(unsigned)(ICANON | ECHO);
    t.c_iflag &= ~(unsigned)(IXON | ICRNL);
    t.c_cc[VMIN] = 1;
    t.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &t);
    g_raw_on = 1;

    fputs("\x1b[?1049h\x1b[?25l", stdout);   /* alt screen, hide cursor */
    fflush(stdout);
    g_alt_on = 1;

    atexit(term_restore);
}

void term_get_size(term_size_t *sz)
{
    struct winsize ws;

    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0) {
        g_cols = ws.ws_col;
        g_rows = ws.ws_row;
    } else {
        g_cols = 80;
        g_rows = 24;
    }
    if (g_cols < 40)
        g_cols = 40;
    if (g_rows < 8)
        g_rows = 8;

    sz->cols = g_cols;
    sz->rows = g_rows;
}

int term_read_key(void)
{
    unsigned char c;
    struct pollfd pfd = { STDIN_FILENO, POLLIN, 0 };

    if (read(STDIN_FILENO, &c, 1) != 1)
        return -1;
    if (c != 0x1b)
        return c;

    /* escape sequence: ESC [ A/B/H/F/5~/6~ */
    if (poll(&pfd, 1, 10) <= 0)
        return 0x1b;
    if (read(STDIN_FILENO, &c, 1) != 1 || c != '[')
        return 0x1b;
    if (poll(&pfd, 1, 10) <= 0)
        return 0x1b;
    if (read(STDIN_FILENO, &c, 1) != 1)
        return 0x1b;

    switch (c) {
    case 'A': return KEY_UP;
    case 'B': return KEY_DOWN;
    case 'C': return KEY_RIGHT;
    case 'D': return KEY_LEFT;
    case 'H': return KEY_HOME;
    case 'F': return KEY_END;
    case '5':
    case '6':
        {
            unsigned char tilde;
            if (read(STDIN_FILENO, &tilde, 1) == 1 && tilde == '~')
                return c == '5' ? KEY_PGUP : KEY_PGDN;
        }
        return 0x1b;
    default:
        return 0x1b;
    }
}

int term_should_quit(void)
{
    return g_quit;
}

void term_request_quit(void)
{
    g_quit = 1;
}

int term_take_winch(void)
{
    if (g_winch) {
        g_winch = 0;
        return 1;
    }
    return 0;
}
