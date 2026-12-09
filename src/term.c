/*
 * term.c - raw mode, alternate screen, window size, key decoding, signal
 * handling and the output buffer.
 */
#define _GNU_SOURCE

#include "term.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>
#include <sys/ioctl.h>

/*
 * Sequences written when entering / leaving. The fatal one starts with CAN
 * (0x18), which aborts an escape sequence the crash may have cut in half.
 */
static const char SEQ_ENTER[] = "\x1b[?1049h\x1b[?25l\x1b[H\x1b[2J";
static const char SEQ_LEAVE[] = "\x1b[0m\x1b[?25h\x1b[?1049l";
static const char SEQ_FATAL[] = "\x18\x1b[0m\x1b[?25h\x1b[?1049l";

static struct termios g_orig_tio;
static int g_have_tio;          /* g_orig_tio is valid */
static int g_atexit_done;
static volatile sig_atomic_t g_raw_on, g_alt_on;
static volatile sig_atomic_t g_winch, g_quit, g_quit_sig, g_tstp, g_cont;
static int g_pipe[2] = { -1, -1 };

static int write_all(int fd, const void *data, size_t len, int bail_on_quit);

static const int FATAL_SIGS[] = { SIGSEGV, SIGBUS, SIGABRT, SIGFPE, SIGILL };
static const int QUIT_SIGS[]  = { SIGINT, SIGTERM, SIGHUP, SIGQUIT };

/* ------------------------------------------------------------------ */
/* signal handlers                                                     */
/* ------------------------------------------------------------------ */

static void poke(void)
{
    int saved = errno;

    if (g_pipe[1] >= 0) {
        ssize_t r = write(g_pipe[1], "x", 1);   /* full pipe is fine */
        (void)r;
    }
    errno = saved;
}

static void on_winch(int sig) { (void)sig; g_winch = 1; poke(); }
static void on_tstp(int sig)  { (void)sig; g_tstp = 1; poke(); }
static void on_cont(int sig)  { (void)sig; g_cont = 1; poke(); }

static void on_quit(int sig)
{
    if (!g_quit)
        g_quit_sig = sig;
    g_quit = 1;
    poke();
}

/* Only async-signal-safe calls: write, tcsetattr, sigaction, sigprocmask,
 * raise. */
static void on_fatal(int sig)
{
    struct sigaction sa;
    sigset_t set;
    ssize_t r;

    if (g_alt_on) {
        r = write(STDOUT_FILENO, SEQ_FATAL, sizeof SEQ_FATAL - 1);
        (void)r;
    }
    if (g_raw_on)
        tcsetattr(STDIN_FILENO, TCSANOW, &g_orig_tio);

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = SIG_DFL;
    sigemptyset(&sa.sa_mask);
    sigaction(sig, &sa, NULL);
    sigemptyset(&set);
    sigaddset(&set, sig);
    sigprocmask(SIG_UNBLOCK, &set, NULL);
    raise(sig);
    /* a fault re-executes the faulting instruction on return: default now */
}

static void set_handler(int sig, void (*fn)(int))
{
    struct sigaction sa;

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = fn;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;            /* no SA_RESTART: poll()/read() see EINTR */
    sigaction(sig, &sa, NULL);
}

void term_install_signals(void)
{
    size_t i;

    if (g_pipe[0] < 0 && pipe2(g_pipe, O_NONBLOCK | O_CLOEXEC) != 0)
        g_pipe[0] = g_pipe[1] = -1;

    set_handler(SIGWINCH, on_winch);
    set_handler(SIGTSTP, on_tstp);
    set_handler(SIGCONT, on_cont);
    for (i = 0; i < sizeof QUIT_SIGS / sizeof QUIT_SIGS[0]; i++)
        set_handler(QUIT_SIGS[i], on_quit);
    for (i = 0; i < sizeof FATAL_SIGS / sizeof FATAL_SIGS[0]; i++)
        set_handler(FATAL_SIGS[i], on_fatal);
}

int term_wakeup_fd(void)
{
    return g_pipe[0];
}

void term_drain_wakeup(void)
{
    char tmp[64];

    if (g_pipe[0] < 0)
        return;
    while (read(g_pipe[0], tmp, sizeof tmp) > 0)
        ;
}

/* ------------------------------------------------------------------ */
/* raw mode / alternate screen                                         */
/* ------------------------------------------------------------------ */

static void enter(void)
{
    if (g_have_tio && !g_raw_on) {
        struct termios t = g_orig_tio;

        t.c_lflag &= ~(unsigned)(ICANON | ECHO);
        t.c_iflag &= ~(unsigned)(IXON | ICRNL);
        t.c_cc[VMIN] = 1;
        t.c_cc[VTIME] = 0;
        if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &t) == 0)
            g_raw_on = 1;
    }
    if (!g_alt_on) {
        g_alt_on = 1;           /* set first: a crash mid-write still leaves */
        write_all(STDOUT_FILENO, SEQ_ENTER, sizeof SEQ_ENTER - 1, 0);
    }
}

static void leave(void)
{
    if (g_raw_on) {
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &g_orig_tio);
        g_raw_on = 0;
    }
    if (g_alt_on) {
        write_all(STDOUT_FILENO, SEQ_LEAVE, sizeof SEQ_LEAVE - 1, 0);
        g_alt_on = 0;
    }
}

void term_restore(void)
{
    leave();
}

void term_setup(void)
{
    if (tcgetattr(STDIN_FILENO, &g_orig_tio) == 0)
        g_have_tio = 1;
    if (!g_atexit_done) {
        atexit(term_restore);
        g_atexit_done = 1;
    }
    enter();
}

void term_resume(void)
{
    /*
     * After SIGCONT the shell may have put the tty back in cooked mode and
     * left the alternate screen: force both again.
     */
    g_raw_on = 0;
    g_alt_on = 0;
    enter();
}

void term_suspend(void)
{
    sigset_t set;

    leave();

    set_handler(SIGTSTP, SIG_DFL);
    sigemptyset(&set);
    sigaddset(&set, SIGTSTP);
    sigprocmask(SIG_UNBLOCK, &set, NULL);
    raise(SIGTSTP);             /* stops here; orphaned pgrps ignore it */

    /* continued */
    set_handler(SIGTSTP, on_tstp);
    g_tstp = 0;
    term_resume();
    g_cont = 0;                 /* this SIGCONT is handled already */
}

void term_get_size(term_size_t *sz)
{
    struct winsize ws;

    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0) {
        sz->cols = ws.ws_col;
        sz->rows = ws.ws_row;
    } else {
        sz->cols = 80;
        sz->rows = 24;
    }
}

/* ------------------------------------------------------------------ */
/* input                                                               */
/* ------------------------------------------------------------------ */

/* One byte with a short timeout, for the tail of an escape sequence. */
static int read_tail(unsigned char *c)
{
    struct pollfd pfd = { STDIN_FILENO, POLLIN, 0 };

    if (poll(&pfd, 1, 10) <= 0)
        return 0;
    return read(STDIN_FILENO, c, 1) == 1;
}

int term_read_key(void)
{
    unsigned char c;
    ssize_t n = read(STDIN_FILENO, &c, 1);

    if (n < 0 && (errno == EINTR || errno == EAGAIN))
        return KEY_NONE;
    if (n != 1)
        return KEY_EOF;
    if (c != 0x1b)
        return c;

    /* escape sequence: ESC [ A/B/C/D/H/F/Z/5~/6~ */
    if (!read_tail(&c) || c != '[')
        return 0x1b;
    if (!read_tail(&c))
        return 0x1b;

    switch (c) {
    case 'A': return KEY_UP;
    case 'B': return KEY_DOWN;
    case 'C': return KEY_RIGHT;
    case 'D': return KEY_LEFT;
    case 'H': return KEY_HOME;
    case 'F': return KEY_END;
    case 'Z': return KEY_BTAB;
    case '5':
    case '6':
        {
            unsigned char tilde;
            if (read_tail(&tilde) && tilde == '~')
                return c == '5' ? KEY_PGUP : KEY_PGDN;
        }
        return 0x1b;
    default:
        return 0x1b;
    }
}

/* ------------------------------------------------------------------ */
/* flags                                                               */
/* ------------------------------------------------------------------ */

int term_should_quit(void)
{
    return g_quit;
}

void term_request_quit(void)
{
    g_quit = 1;
}

void term_exit_for_signal(void)
{
    int sig = g_quit_sig;

    if (sig == 0)
        return;
    if (sig == SIGQUIT)
        exit(128 + SIGQUIT);
    set_handler(sig, SIG_DFL);
    {
        sigset_t set;
        sigemptyset(&set);
        sigaddset(&set, sig);
        sigprocmask(SIG_UNBLOCK, &set, NULL);
    }
    raise(sig);
    exit(128 + sig);            /* not reached */
}

void term_request_suspend(void)
{
    g_tstp = 1;
}

int term_take_suspend(void)
{
    if (g_tstp) {
        g_tstp = 0;
        return 1;
    }
    return 0;
}

int term_take_cont(void)
{
    if (g_cont) {
        g_cont = 0;
        return 1;
    }
    return 0;
}

int term_take_winch(void)
{
    if (g_winch) {
        g_winch = 0;
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* output buffer                                                       */
/* ------------------------------------------------------------------ */

static int buf_reserve(term_buf_t *b, size_t extra)
{
    size_t need = b->len + extra + 1, cap;
    char *p;

    if (need <= b->cap)
        return 0;
    cap = b->cap ? b->cap : 4096;
    while (cap < need)
        cap *= 2;
    p = realloc(b->data, cap);
    if (!p)
        return -1;
    b->data = p;
    b->cap = cap;
    return 0;
}

void term_buf_reset(term_buf_t *b)
{
    b->len = 0;
}

void term_buf_free(term_buf_t *b)
{
    free(b->data);
    b->data = NULL;
    b->len = b->cap = 0;
}

int term_buf_append(term_buf_t *b, const char *s, size_t n)
{
    if (buf_reserve(b, n) != 0)
        return -1;
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
    return 0;
}

int term_buf_puts(term_buf_t *b, const char *s)
{
    return term_buf_append(b, s, strlen(s));
}

int term_buf_printf(term_buf_t *b, const char *fmt, ...)
{
    va_list ap;
    int n;

    if (buf_reserve(b, 0) != 0)
        return -1;
    va_start(ap, fmt);
    n = vsnprintf(b->data + b->len, b->cap - b->len, fmt, ap);
    va_end(ap);
    if (n < 0)
        return -1;
    if ((size_t)n >= b->cap - b->len) {
        if (buf_reserve(b, (size_t)n) != 0) {
            b->data[b->len] = '\0';
            return -1;
        }
        va_start(ap, fmt);
        vsnprintf(b->data + b->len, b->cap - b->len, fmt, ap);
        va_end(ap);
    }
    b->len += (size_t)n;
    return 0;
}

static int write_all(int fd, const void *data, size_t len, int bail_on_quit)
{
    const char *p = data;

    while (len > 0) {
        ssize_t n = write(fd, p, len);

        if (n > 0) {
            p += n;
            len -= (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) {
            if (bail_on_quit && g_quit)
                return -1;
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd pfd = { fd, POLLOUT, 0 };
            if (poll(&pfd, 1, 1000) < 0 && errno != EINTR)
                return -1;
            if (bail_on_quit && g_quit)
                return -1;
            continue;
        }
        return -1;
    }
    return 0;
}

int term_write_all(int fd, const void *data, size_t len)
{
    return write_all(fd, data, len, 1);
}
