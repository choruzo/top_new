/*
 * term.h - terminal ownership: raw mode, alternate screen, window size,
 * key decoding and signal flags. No drawing and no /proc here.
 */
#ifndef MTOP_TERM_H
#define MTOP_TERM_H

/* read_key() returns these for keys that are not a single byte. */
#define KEY_UP    1000
#define KEY_DOWN  1001
#define KEY_LEFT  1002
#define KEY_RIGHT 1003
#define KEY_HOME  1004
#define KEY_END   1005
#define KEY_PGUP  1006
#define KEY_PGDN  1007

typedef struct {
    int cols;
    int rows;
} term_size_t;

/* Install SIGWINCH (resize flag) and SIGINT/SIGTERM (quit flag) handlers. */
void term_install_signals(void);

/* Enter raw mode and the alternate screen; restores at exit via atexit. */
void term_setup(void);

/* Restore the terminal (raw mode off, alternate screen off, cursor visible). */
void term_restore(void);

/* Read the window size, clamped to at least 40x8. */
void term_get_size(term_size_t *sz);

/* Decode one key, including ESC [ ... sequences. Returns -1 on read error. */
int term_read_key(void);

/* Quit flag shared with the signal handler. */
int term_should_quit(void);
void term_request_quit(void);

/* Returns 1 and clears the flag if a SIGWINCH is pending. */
int term_take_winch(void);

#endif /* MTOP_TERM_H */
