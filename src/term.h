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
 * Decode one key, including ESC [ ... sequences. Returns KEY_EOF on EOF or
 * read error and KEY_NONE if the read was interrupted by a signal.
 */
int term_read_key(void);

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
