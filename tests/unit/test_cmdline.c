/*
 * test_cmdline.c - unit tests for the command-line cache: NUL to space,
 * trailing separators, control characters, truncation at a UTF-8 boundary,
 * the "one read per (pid, starttime)" cache and gc().
 */
#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "cmdline.h"
#include "proc.h"
#include "util.h"

static int g_checks;
static int g_failures;

static void check(int cond, const char *name)
{
    g_checks++;
    if (cond) {
        printf("ok   %s\n", name);
    } else {
        printf("FAIL %s\n", name);
        g_failures++;
    }
}

static void check_str(const char *got, const char *want, const char *name)
{
    g_checks++;
    if (got && strcmp(got, want) == 0) {
        printf("ok   %s\n", name);
    } else {
        printf("FAIL %s: got '%s', want '%s'\n",
               name, got ? got : "(null)", want);
        g_failures++;
    }
}

/* Straight UTF-8 shape check: every sequence is complete. */
static int utf8_ok(const char *s, size_t n)
{
    size_t i = 0;

    while (i < n) {
        unsigned char c = (unsigned char)s[i];
        size_t need, k;

        if (c < 0x80)
            need = 0;
        else if ((c & 0xe0) == 0xc0)
            need = 1;
        else if ((c & 0xf0) == 0xe0)
            need = 2;
        else if ((c & 0xf8) == 0xf0)
            need = 3;
        else
            return 0;
        if (i + need >= n)
            return 0;
        for (k = 1; k <= need; k++)
            if (((unsigned char)s[i + k] & 0xc0) != 0x80)
                return 0;
        i += need + 1;
    }
    return 1;
}

static int write_bytes(const char *path, const void *buf, size_t n)
{
    FILE *f = fopen(path, "wb");
    int rc;

    if (!f)
        return -1;
    rc = fwrite(buf, 1, n, f) == n ? 0 : -1;
    if (fclose(f) != 0)
        rc = -1;
    return rc;
}

static int write_text(const char *path, const char *text, size_t n)
{
    return write_bytes(path, text, n);
}

int main(void)
{
    char dir[] = "/tmp/mtop-cmdline-XXXXXX";
    char path[512];
    proc_t frame[2];

    if (!mkdtemp(dir)) {
        perror("mkdtemp");
        return 1;
    }
    snprintf(path, sizeof path, "%s/100", dir);
    if (mkdir(path, 0700) != 0) {
        perror("mkdir");
        rmdir(dir);
        return 1;
    }

    /* Fixture with real files under --proc-root. */
    proc_root_set("tests/fixtures/basic");
    sysconst_init();
    cmdline_free();
    check_str(cmdline_get(6, 60), "/bin/bash -i", "fixture cmdline read");
    check(cmdline_get(2, 20) == NULL, "empty cmdline is NULL");

    /* Temp tree for the mutable cases. */
    proc_root_set(dir);
    cmdline_free();

    snprintf(path, sizeof path, "%s/100/cmdline", dir);
    check(write_text(path, "echo\0hello\0world\0", 18) == 0,
          "write basic cmdline");
    check_str(cmdline_get(100, 1234), "echo hello world",
              "NUL separators become spaces");
    check(cmdline_get(100, 1234) == cmdline_get(100, 1234),
          "cached string keeps its address");
    check(cmdline_get(101, 1) == NULL, "missing cmdline is NULL");

    /* No extra read for the same (pid, starttime), even if the file changes. */
    check(write_text(path, "changed\0now\0", 12) == 0, "rewrite cmdline");
    check_str(cmdline_get(100, 1234), "echo hello world", "cache is not re-read");
    frame[0].pid = 100;
    frame[0].starttime = 1234;
    cmdline_gc(frame, 1);
    check_str(cmdline_get(100, 1234), "echo hello world",
              "gc keeps a process that is still there");
    cmdline_gc(frame, 0);
    check_str(cmdline_get(100, 1234), "changed now",
              "gc drops a process that is gone");

    /* A different starttime is a different process (pid reuse). */
    check_str(cmdline_get(100, 9999), "changed now",
              "new starttime re-reads the file");

    /* Control characters become '?', trailing separators are removed. */
    check(write_text(path, "a\0b\nc\td\x01" "e\0", 10) == 0,
          "write controls cmdline");
    check_str(cmdline_get(100, 1), "a b?c?d?e", "control chars become '?'");

    /* Empty file and only separators both mean "no command line". */
    check(write_text(path, "", 0) == 0, "truncate cmdline");
    check(cmdline_get(100, 2) == NULL, "empty file is NULL");
    check(write_text(path, "\0\0\0", 3) == 0, "write separators only");
    check(cmdline_get(100, 3) == NULL, "only separators is NULL");

    /* Truncation: 2000 bytes of 2-byte UTF-8, cut at the 1 KiB limit. */
    {
        char big[2000];
        size_t i, gotlen;
        const char *got;
        int ok;

        for (i = 0; i < sizeof big; i += 2) {
            big[i] = (char)0xc3;
            big[i + 1] = (char)0xa9;
        }
        check(write_bytes(path, big, sizeof big) == 0, "write long cmdline");
        got = cmdline_get(100, 4);
        gotlen = got ? strlen(got) : 0;
        ok = got != NULL && gotlen > 900 && gotlen <= 1023 &&
             strcmp(got + gotlen - 3, "...") == 0 &&
             utf8_ok(got, gotlen - 3);
        check(ok, "long cmdline truncated at a UTF-8 boundary");
    }

    /* Churn larger than the 1024-entry table: LRU eviction and compaction. */
    {
        char text[200];
        size_t k;

        memset(text, 'x', sizeof text - 1);
        text[sizeof text - 1] = '\0';
        check(write_text(path, text, sizeof text - 1) == 0,
              "write churn cmdline");
        for (k = 1; k <= 1024; k++)
            cmdline_get(100, 10000 + k);
        frame[0].pid = 100;
        frame[0].starttime = 10001;
        cmdline_gc(frame, 1);
        check(cmdline_get(100, 10001) != NULL, "cache survives compaction");
        for (k = 1; k <= 1023; k++)
            cmdline_get(100, 20000 + k);
        check(cmdline_get(100, 20001) != NULL, "cache serves after churn");
        cmdline_gc(frame, 0);
        check(cmdline_get(100, 10001) != NULL, "empty gc resets the arena");
    }

    cmdline_free();

    snprintf(path, sizeof path, "%s/100/cmdline", dir);
    unlink(path);
    snprintf(path, sizeof path, "%s/100", dir);
    rmdir(path);
    rmdir(dir);

    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
