/*
 * term.c - raw mode, alternate screen, window size, key decoding, signal
 * handling and the output buffer.
 */
#define _GNU_SOURCE

#include "term.h"

#include "config.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>

/*
 * Sequences written when entering / leaving. Autowrap is off while the
 * alternate screen is up (?7l): a row that is wider than the canvas thinks
 * (a character the terminal draws wider) is clipped at the right edge
 * instead of spilling into the next row. Leaving starts with CAN (0x18),
 * which aborts an escape sequence a crash or a quit may have cut in half,
 * and ends a synchronized update (?2026) a cut frame may have left open.
 */
static const char SEQ_ENTER[] = "\x1b[?1049h\x1b[?7l\x1b[?25l\x1b[H\x1b[2J";
static const char SEQ_LEAVE[] = "\x18\x1b[?2026l"
                                "\x1b[?1006l\x1b[?1002l\x1b[?1000l"
                                "\x1b[0m\x1b[?7h\x1b[?25h\x1b[?1049l";
#define SEQ_FATAL SEQ_LEAVE
/* Button press/release reports (1000) in SGR encoding (1006). Mouse off is
 * part of every leave sequence above, whether it was turned on or not:
 * terminals ignore resetting a mode that is not set. */
static const char SEQ_MOUSE_ON[]  = "\x1b[?1000h\x1b[?1006h";
static const char SEQ_MOUSE_OFF[] = "\x1b[?1006l\x1b[?1002l\x1b[?1000l";
/* Motion reports while a button is down (1002), only during a drag. */
static const char SEQ_DRAG_ON[]   = "\x1b[?1002h";
static const char SEQ_DRAG_OFF[]  = "\x1b[?1002l";

static struct termios g_orig_tio;
static int g_have_tio;          /* g_orig_tio is valid */
static int g_atexit_done;
static volatile sig_atomic_t g_raw_on, g_alt_on;
static volatile sig_atomic_t g_winch, g_quit, g_quit_sig, g_tstp, g_cont;
static int g_pipe[2] = { -1, -1 };
static int g_mouse;             /* mouse reporting wanted */
static int g_drag;              /* motion reports while dragging */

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
        if (g_mouse)
            write_all(STDOUT_FILENO, SEQ_MOUSE_ON, sizeof SEQ_MOUSE_ON - 1, 0);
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
        g_drag = 0;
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

/*
 * Input is read into a small buffer so that a burst (a pasted string,
 * wheel events) costs one read() and every sequence can be decoded from
 * memory. A sequence split across reads is completed by waiting a little
 * for the rest.
 */
#define ESC_WAIT_MS  50     /* lone Esc vs. the start of a sequence      */
#define SEQ_WAIT_MS  100    /* rest of a sequence already started        */
#define SEQ_MAX      32     /* longer CSI sequences are garbage          */
/*
 * A sequence can still arrive in pieces further apart than the waits above
 * (a slow SSH link). Its bytes must not become keys ('[' renices, 'M'
 * sorts by memory), so the decoder remembers across reads:
 *  - a CSI / SS3 sequence cut short: the rest of it (parameter bytes and
 *    the final byte) is dropped when it comes, for up to SKIP_MS;
 *  - an Esc delivered alone: a '[' that follows within LATE_MS starts a
 *    sequence, not a key.
 */
#define SKIP_MS      1500
#define LATE_MS      500

static unsigned char g_in[512];
static size_t g_in_pos, g_in_len;
static term_mouse_t g_mev;

int term_input_pending(void)
{
    return g_in_pos < g_in_len;
}

/*
 * Read more bytes, waiting at most timeout_ms (-1 = do not wait: the caller
 * knows stdin is readable). Returns >0 bytes read, 0 on timeout, -1 on EOF
 * or error, -2 if interrupted.
 */
static int fill(int timeout_ms)
{
    ssize_t n;

    if (g_in_pos > 0) {
        memmove(g_in, g_in + g_in_pos, g_in_len - g_in_pos);
        g_in_len -= g_in_pos;
        g_in_pos = 0;
    }
    if (g_in_len == sizeof g_in)
        return 0;
    if (timeout_ms >= 0) {
        struct pollfd pfd = { STDIN_FILENO, POLLIN, 0 };
        int r = poll(&pfd, 1, timeout_ms);

        if (r == 0)
            return 0;
        if (r < 0)
            return errno == EINTR ? -2 : -1;
    }
    n = read(STDIN_FILENO, g_in + g_in_len, sizeof g_in - g_in_len);
    if (n < 0)
        return (errno == EINTR || errno == EAGAIN) ? -2 : -1;
    if (n == 0)
        return -1;
    g_in_len += (size_t)n;
    return (int)n;
}

/* Byte at offset off of the undecoded input, waiting up to ms for it.
 * Returns -1 if it did not arrive. */
static int peek(size_t off, int ms)
{
    while (g_in_pos + off >= g_in_len) {
        if (fill(ms) <= 0)
            return -1;
    }
    return g_in[g_in_pos + off];
}

static void consume(size_t n)
{
    g_in_pos += n;
    if (g_in_pos >= g_in_len)
        g_in_pos = g_in_len = 0;
}

/* xterm-style "CSI n ~" keys. */
static int tilde_key(int n)
{
    switch (n) {
    case 1: case 7: return KEY_HOME;
    case 2:  return KEY_INS;
    case 3:  return KEY_DEL;
    case 4: case 8: return KEY_END;
    case 5:  return KEY_PGUP;
    case 6:  return KEY_PGDN;
    case 11: return KEY_F(1);
    case 12: return KEY_F(2);
    case 13: return KEY_F(3);
    case 14: return KEY_F(4);
    case 15: return KEY_F(5);
    case 17: return KEY_F(6);
    case 18: return KEY_F(7);
    case 19: return KEY_F(8);
    case 20: return KEY_F(9);
    case 21: return KEY_F(10);
    case 23: return KEY_F(11);
    case 24: return KEY_F(12);
    default: return KEY_NONE;
    }
}

/* Final byte of a CSI or SS3 sequence without modifiers. */
static int final_key(int f)
{
    switch (f) {
    case 'A': return KEY_UP;
    case 'B': return KEY_DOWN;
    case 'C': return KEY_RIGHT;
    case 'D': return KEY_LEFT;
    case 'H': return KEY_HOME;
    case 'F': return KEY_END;
    case 'P': return KEY_F(1);
    case 'Q': return KEY_F(2);
    case 'R': return KEY_F(3);
    case 'S': return KEY_F(4);
    case 'Z': return KEY_BTAB;
    default:  return KEY_NONE;
    }
}

static int alt_arrow(int f)
{
    switch (f) {
    case 'A': return KEY_ALT_UP;
    case 'B': return KEY_ALT_DOWN;
    case 'C': return KEY_ALT_RIGHT;
    default:  return KEY_ALT_LEFT;
    }
}

static void set_mouse(int b, int x, int y, int release)
{
    memset(&g_mev, 0, sizeof g_mev);
    g_mev.mods = b & (4 | 8 | 16);
    g_mev.motion = (b & 32) != 0;
    g_mev.x = x - 1;
    g_mev.y = y - 1;
    g_mev.press = !release;
    if (b & 64) {
        g_mev.button = (b & 3) == 0 ? MOUSE_WHEEL_UP
                     : (b & 3) == 1 ? MOUSE_WHEEL_DOWN : MOUSE_OTHER;
        g_mev.press = 1;
    } else if (b & 128) {
        g_mev.button = MOUSE_OTHER;     /* extra buttons 8..11 */
    } else {
        g_mev.button = (b & 3) == 3 ? MOUSE_RELEASE : (b & 3);
        if ((b & 3) == 3)
            g_mev.press = 0;
    }
}

static double g_skip_until;     /* dropping the rest of a cut sequence */
static double g_esc_at;         /* when a lone Esc was delivered        */

static double mono_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

/* The sequence being decoded was cut short: drop its rest when it comes. */
static int cut_short(void)
{
    g_skip_until = mono_ms() + SKIP_MS;
    return KEY_NONE;
}

/*
 * Parse "[ params final" with the '[' at offset b of the undecoded input
 * (b = 1 after an ESC). Params are digits and ';'; anything else that is a
 * valid parameter or intermediate byte makes the sequence unknown. Returns
 * the key; *len gets the bytes used.
 */
static int parse_csi(size_t b, size_t *len)
{
    int p[4] = { 0, 0, 0, 0 }, np = 0, odd = 0, lt = 0;
    size_t off = b + 1;
    int c;

    c = peek(off, SEQ_WAIT_MS);
    if (c == '[') {                     /* Linux console: ESC [ [ A..E */
        c = peek(b + 2, SEQ_WAIT_MS);
        if (c < 0) {
            *len = b + 2;
            return cut_short();
        }
        *len = b + 3;
        return (c >= 'A' && c <= 'E') ? KEY_F(c - 'A' + 1) : KEY_NONE;
    }
    if (c == 'M') {                     /* legacy X10 mouse: 3 raw bytes */
        int mb = peek(b + 2, SEQ_WAIT_MS), x = peek(b + 3, SEQ_WAIT_MS),
            y = peek(b + 4, SEQ_WAIT_MS);

        if (mb < 0 || x < 0 || y < 0) {
            *len = g_in_len - g_in_pos;
            return KEY_NONE;
        }
        *len = b + 5;
        set_mouse(mb - 32, x - 32, y - 32, (mb & 3) == 3);
        return KEY_MOUSE;
    }
    if (c == '<') {
        lt = 1;
        off++;
    }
    for (;;) {
        c = peek(off, SEQ_WAIT_MS);
        if (c < 0) {                    /* cut short: drop what we have */
            *len = off;
            return cut_short();
        }
        if (c >= '0' && c <= '9') {
            if (np == 0)
                np = 1;
            if (p[np - 1] < 100000)
                p[np - 1] = p[np - 1] * 10 + (c - '0');
        } else if (c == ';') {
            if (np == 0)
                np = 1;
            if (np < 4)
                np++;
            else
                odd = 1;
        } else if (c >= 0x20 && c <= 0x3F) {
            odd = 1;                    /* other parameter/intermediate */
        } else if (c >= 0x40 && c <= 0x7E) {
            break;                      /* final byte */
        } else {
            /* not part of a sequence (another ESC, a control byte):
             * drop what came before it and leave it for the next call */
            *len = off;
            return KEY_NONE;
        }
        off++;
        if (off >= b + SEQ_MAX) {       /* runaway: skip it */
            *len = off;
            return cut_short();
        }
    }
    *len = off + 1;
    if (odd)
        return KEY_NONE;
    if (lt) {                           /* SGR mouse: < b ; x ; y M/m */
        if ((c != 'M' && c != 'm') || np != 3 || p[1] < 1 || p[2] < 1)
            return KEY_NONE;
        set_mouse(p[0], p[1], p[2], c == 'm');
        return KEY_MOUSE;
    }
    if (c == '~')
        return np >= 2 && p[1] > 1 ? KEY_NONE : tilde_key(p[0]);
    /* Alt+arrows: "1;3A" (xterm), "1;9A" (meta in some terminals); other
     * modified keys ("1;5A", "1;2P") are not used */
    if (np >= 2 && (p[1] == 3 || p[1] == 9) && c >= 'A' && c <= 'D')
        return alt_arrow(c);
    if (np >= 2 && p[1] > 1)
        return KEY_NONE;
    return final_key(c);
}

/*
 * The rest of a sequence that was cut short: parameter and intermediate
 * bytes and its final byte are dropped. 1 if the next byte was dropped.
 */
static int skip_rest(void)
{
    int c;

    if (g_skip_until == 0.0)
        return 0;
    c = g_in[g_in_pos];
    if (mono_ms() > g_skip_until || c < 0x20 || c > 0x7E) {
        g_skip_until = 0.0;             /* too late, or a new key */
        return 0;
    }
    consume(1);
    if (c >= 0x40)
        g_skip_until = 0.0;             /* the final byte: done */
    return 1;
}

int term_read_key(void)
{
    int c, r;
    size_t len;

    if (!term_input_pending()) {
        r = fill(-1);
        if (r == -2)
            return KEY_NONE;
        if (r <= 0)
            return KEY_EOF;
    }
    if (skip_rest())
        return KEY_NONE;
    c = g_in[g_in_pos];
    if (c != 0x1b) {
        /* "[..." just after an Esc that went out alone: the rest of an
         * escape sequence that arrived late, not keys */
        if (c == '[' && g_esc_at != 0.0 && mono_ms() - g_esc_at < LATE_MS) {
            g_esc_at = 0.0;
            if (peek(1, SEQ_WAIT_MS) >= 0) {
                int key = parse_csi(0, &len);

                consume(len);
                return key;
            }
        }
        g_esc_at = 0.0;
        consume(1);
        return c;
    }

    g_esc_at = 0.0;
    c = peek(1, ESC_WAIT_MS);
    if (c < 0) {                        /* nothing followed: a real Esc */
        consume(1);
        g_esc_at = mono_ms();
        return KEY_ESC;
    }
    if (c == '[') {
        int key = parse_csi(1, &len);
        consume(len);
        return key;
    }
    if (c == 'O') {                     /* SS3: ESC O P / ESC O A ... */
        int f = peek(2, SEQ_WAIT_MS);

        if (f < 0) {                    /* its final byte may come later */
            consume(2);
            return cut_short();
        }
        if (f >= 0x40 && f <= 0x7E) {
            consume(3);
            return final_key(f);
        }
        consume(2);
        return KEY_NONE;
    }
    if (c == 0x1b) {
        /* ESC-prefixed arrows (rxvt, and terminals set to send Alt as an
         * Esc prefix): ESC ESC [ A, ESC ESC O A */
        int k = peek(2, SEQ_WAIT_MS), f = k == '[' || k == 'O'
                ? peek(3, SEQ_WAIT_MS) : -1;

        if (f >= 'A' && f <= 'D') {
            consume(4);
            return alt_arrow(f);
        }
        consume(1);                     /* Esc Esc: the first is a key */
        return KEY_ESC;
    }
    consume(2);
    if (c >= 0x20 && c < 0x7F)
        return KEY_ALT(c);
    return KEY_NONE;
}

const term_mouse_t *term_mouse(void)
{
    return &g_mev;
}

/* ------------------------------------------------------------------ */
/* mouse                                                               */
/* ------------------------------------------------------------------ */

static int has_prefix(const char *s, const char *p)
{
    return strncmp(s, p, strlen(p)) == 0;
}

int term_mouse_wanted(int cfg)
{
    static const char *const known[] = {
        "xterm", "screen", "tmux", "rxvt", "alacritty", "foot", "kitty",
        "wezterm", "st-", "contour", "konsole", "gnome", "vte", "iterm",
        "mintty", "putty",
    };
    const char *t = getenv("TERM");
    size_t i;

    if (cfg == CONFIG_OFF)
        return 0;
    if (!t || !*t || strcmp(t, "dumb") == 0)
        return 0;
    if (cfg == CONFIG_ON)
        return 1;
    if (strcmp(t, "st") == 0)
        return 1;
    for (i = 0; i < sizeof known / sizeof known[0]; i++)
        if (has_prefix(t, known[i]))
            return 1;
    return 0;                           /* linux, vt100, vt102, unknown */
}

void term_set_mouse(int on)
{
    on = on != 0;
    if (on == g_mouse)
        return;
    g_mouse = on;
    if (!on)
        g_drag = 0;             /* SEQ_MOUSE_OFF turns 1002 off too */
    if (g_alt_on) {
        if (on)
            write_all(STDOUT_FILENO, SEQ_MOUSE_ON, sizeof SEQ_MOUSE_ON - 1, 0);
        else
            write_all(STDOUT_FILENO, SEQ_MOUSE_OFF, sizeof SEQ_MOUSE_OFF - 1, 0);
    }
}

int term_mouse_on(void)
{
    return g_mouse;
}

void term_mouse_drag(int on)
{
    on = on != 0 && g_mouse;
    if (on == g_drag)
        return;
    g_drag = on;
    if (g_alt_on) {
        if (on)
            write_all(STDOUT_FILENO, SEQ_DRAG_ON, sizeof SEQ_DRAG_ON - 1, 0);
        else
            write_all(STDOUT_FILENO, SEQ_DRAG_OFF, sizeof SEQ_DRAG_OFF - 1, 0);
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
