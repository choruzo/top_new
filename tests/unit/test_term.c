/*
 * test_term.c - the key decoder fed in chunks with gaps between them, as
 * a slow link delivers escape sequences: a child process writes into a
 * pipe that is our stdin, and the keys that come out are compared.
 */
#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "term.h"

static int failures;

#define CHECK(cond, ...) do { if (!(cond)) { failures++; \
    fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
    fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

static void nap(int ms)
{
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };

    while (nanosleep(&ts, &ts) != 0)
        ;
}

/*
 * chunks: strings written one by one, gaps[i] ms after chunk i. The keys
 * read until EOF (KEY_NONE left out) must equal want[0..nwant).
 */
static void feed(const char *what, const char *const *chunks,
                 const int *gaps, int nchunks, const int *want, int nwant)
{
    int fd[2], keys[64], n = 0, i, k;
    pid_t pid;

    if (pipe(fd) != 0) {
        CHECK(0, "pipe");
        return;
    }
    pid = fork();
    if (pid == 0) {
        close(fd[0]);
        for (i = 0; i < nchunks; i++) {
            ssize_t r = write(fd[1], chunks[i], strlen(chunks[i]));

            (void)r;
            nap(gaps[i]);
        }
        _exit(0);
    }
    close(fd[1]);
    dup2(fd[0], STDIN_FILENO);
    close(fd[0]);
    while ((k = term_read_key()) != KEY_EOF)
        if (k != KEY_NONE && n < 64)
            keys[n++] = k;
    waitpid(pid, NULL, 0);
    CHECK(n == nwant, "%s: %d keys, want %d", what, n, nwant);
    for (i = 0; i < n && i < nwant; i++)
        CHECK(keys[i] == want[i], "%s: key %d is %d, want %d", what, i,
              keys[i], want[i]);
}

#define FEED(what, ch, gp, ...) do { \
    static const char *const c_[] = ch; static const int g_[] = gp; \
    static const int w_[] = { __VA_ARGS__ }; \
    feed(what, c_, g_, (int)(sizeof c_ / sizeof c_[0]), w_, \
         (int)(sizeof w_ / sizeof w_[0])); } while (0)
#define L(...) { __VA_ARGS__ }

int main(void)
{
    FEED("whole", L("ab\x1b[A\x1b[1;3B\x1bOP"), L(0),
         'a', 'b', KEY_UP, KEY_ALT_DOWN, KEY_F(1));
    /* the rest of Alt+Up 30 ms after its Esc: still one key */
    FEED("short gap", L("\x1b", "[1;3A", "q"), L(30, 0, 0),
         KEY_ALT_UP, 'q');
    /* 150 ms: the Esc went out alone, the rest is not '[' '1' ';' ... */
    FEED("late csi", L("\x1b", "[1;3A", "q"), L(150, 0, 0),
         KEY_ESC, KEY_ALT_UP, 'q');
    /* an SGR mouse report cut for 300 ms: its 'M' is not a key */
    FEED("cut mouse", L("\x1b[<0;10", ";5M", "q"), L(300, 0, 0), 'q');
    FEED("cut csi", L("\x1b[", "1;3A", "x"), L(300, 0, 0), 'x');
    FEED("cut ss3", L("\x1bO", "A", "z"), L(300, 0, 0), 'z');
    /* a lone Esc and keys long after it are keys */
    FEED("esc then keys", L("\x1b", "[", "M"), L(700, 300, 0),
         KEY_ESC, '[', 'M');
    /* the rest of a cut sequence too late to be one: keys again */
    FEED("skip expires", L("\x1b[1", "M"), L(1800, 0), 'M');

    if (failures) {
        fprintf(stderr, "test_term: %d failures\n", failures);
        return 1;
    }
    printf("test_term: ok\n");
    return 0;
}
