/*
 * term.h - terminal ownership: raw mode, alternate screen, window size,
 * key decoding, signal flags and the output buffer. No drawing and no /proc
 * here.
 *
 * Signals: handlers only set flags (and poke a self-pipe so poll() wakes up),
 * except for fatal signals, whose handler restores the terminal with
 * async-signal-safe calls and re-raises. The main loop polls
 * term_wakeup_fd() together with stdin and reacts to the flags.
 */
#ifndef MTOP_TERM_H
#define MTOP_TERM_H

#include <stddef.h>

/* read_key() returns these for keys that are not a single byte. */
#define KEY_EOF   (-1)   /* stdin closed or read error: quit */
#define KEY_NONE  (-2)   /* interrupted, nothing read        */
#define KEY_UP    1000
#define KEY_DOWN  1001
#define KEY_LEFT  1002
#define KEY_RIGHT 1003
#define KEY_HOME  1004
#define KEY_END   1005
#define KEY_PGUP  1006
#define KEY_PGDN  1007
#define KEY_BTAB  1008   /* Shift-Tab (ESC [ Z) */
#define KEY_INS   1009
#define KEY_DEL   1010
#define KEY_ESC   0x1b   /* a lone Esc (no byte followed within ~50 ms) */
#define KEY_F(n)  (1100 + (n))   /* F1..F12 */
#define KEY_MOUSE 1200   /* details in term_mouse()                     */
/* Alt+arrows: ESC [ 1 ; 3 A (also ;9) and ESC ESC [ A / ESC ESC O A.
 * The Linux console keeps Alt+Left/Right to switch consoles. */
#define KEY_ALT_UP    1020
#define KEY_ALT_DOWN  1021
#define KEY_ALT_RIGHT 1022
#define KEY_ALT_LEFT  1023
/* Alt+key (ESC followed by a printable byte); the UI ignores these. */
#define KEY_ALT(c) (0x10000 | (c))

/* Mouse event behind the last KEY_MOUSE (SGR 1006 or legacy X10). */
enum {
    MOUSE_LEFT, MOUSE_MIDDLE, MOUSE_RIGHT, MOUSE_RELEASE,
    MOUSE_WHEEL_UP, MOUSE_WHEEL_DOWN, MOUSE_OTHER
};

typedef struct {
    int button;     /* MOUSE_*                                   */
    int press;      /* 1 = press, 0 = release                    */
    int motion;     /* drag report (not requested, but tolerated) */
    int x, y;       /* 0-based cell                              */
    int mods;       /* 4 shift, 8 meta, 16 ctrl (raw bits)       */
} term_mouse_t;

typedef struct {
    int cols;
    int rows;
} term_size_t;

/*
 * Install all handlers: SIGWINCH (resize flag), SIGINT/SIGTERM/SIGHUP/SIGQUIT
 * (quit flag), SIGTSTP (suspend flag), SIGCONT (continued flag) and the fatal
 * signals (SIGSEGV, SIGBUS, SIGABRT, SIGFPE, SIGILL: restore and re-raise).
 */
void term_install_signals(void);

/*
 * Whether mouse reporting should be on. cfg is config_t.mouse:
 * CONFIG_OFF never, CONFIG_ON always (except TERM=dumb or unset), and
 * CONFIG_AUTO only for terminals known to speak SGR 1006: xterm*, screen*,
 * tmux*, rxvt*, alacritty*, foot*, kitty*, wezterm*, st / st-*, contour*,
 * konsole*, gnome*, vte*, iterm*, mintty*, putty*. Never for linux, vt*,
 * dumb or anything unknown.
 */
int term_mouse_wanted(int cfg);

/* Turn mouse reporting on or off; applied now if the terminal is ours,
 * and again on every resume. Restoring always turns it off. */
void term_set_mouse(int on);
int term_mouse_on(void);

/* Motion reports while a button is held (DEC mode 1002), turned on only
 * while a border is being dragged so moving the mouse costs nothing the
 * rest of the time. Off again on restore; ignored without mouse. */
void term_mouse_drag(int on);

/* The event behind the last KEY_MOUSE. */
const term_mouse_t *term_mouse(void);

/* Enter raw mode and the alternate screen; restores at exit via atexit. */
void term_setup(void);

/* Restore the terminal (raw mode off, alternate screen off, cursor visible). */
void term_restore(void);

/*
 * Leave the terminal as the shell expects it, stop the process for real
 * (SIGTSTP with the default action) and, once continued, take the terminal
 * back. The caller must redraw everything afterwards.
 */
void term_suspend(void);

/* Re-enter raw mode and the alternate screen (after SIGCONT). Idempotent. */
void term_resume(void);

/* Read the real window size (80x24 if it cannot be read). No clamping. */
void term_get_size(term_size_t *sz);

/*
 * Decode one key from a small input buffer: plain bytes, CSI / SS3
 * sequences (xterm, VT220 "ESC [ 11 ~", Linux console "ESC [ [ A"),
 * function keys and mouse reports. A lone Esc is told apart from a
 * sequence by waiting ~50 ms for the next byte. Unknown or malformed
 * sequences are swallowed and give KEY_NONE, and so is the rest of one
 * that arrives in pieces too far apart (it never becomes keys). Returns KEY_EOF on EOF or
 * read error and KEY_NONE if the read was interrupted by a signal.
 */
int term_read_key(void);

/* Bytes already read but not decoded yet: call term_read_key() again
 * before going back to poll(), which would not report them. */
int term_input_pending(void);

/* Read end of the self-pipe the signal handlers write to (for poll()). */
int term_wakeup_fd(void);
void term_drain_wakeup(void);

/* Quit flag shared with the signal handlers. */
int term_should_quit(void);
void term_request_quit(void);

/*
 * If the quit came from SIGINT, SIGTERM or SIGHUP, re-raise it with the
 * default action so the parent sees the right status; SIGQUIT exits with
 * 128+SIGQUIT (no core dump for a requested quit). No-op otherwise.
 * Call after cleaning up.
 */
void term_exit_for_signal(void);

/* Suspend request: SIGTSTP from outside or Ctrl-Z (0x1A) in raw mode. */
void term_request_suspend(void);
int term_take_suspend(void);

/* Returns 1 and clears the flag if a SIGCONT arrived. */
int term_take_cont(void);

/* Returns 1 and clears the flag if a SIGWINCH is pending. */
int term_take_winch(void);

/* ------------------------------------------------------------------ */
/* output buffer: grows as needed, reused across frames                 */
/* ------------------------------------------------------------------ */

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} term_buf_t;

void term_buf_reset(term_buf_t *b);
void term_buf_free(term_buf_t *b);
int term_buf_append(term_buf_t *b, const char *s, size_t n);
int term_buf_puts(term_buf_t *b, const char *s);
int term_buf_printf(term_buf_t *b, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

/*
 * write() everything, handling partial writes, EINTR and EAGAIN. Returns 0
 * on success, -1 on error (or if interrupted while a quit is pending).
 */
int term_write_all(int fd, const void *data, size_t len);

#endif /* MTOP_TERM_H */
