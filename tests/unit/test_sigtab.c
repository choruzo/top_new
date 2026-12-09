/*
 * test_sigtab.c - unit tests for the signal table and sig_from_name():
 * menu order, lookup by name/SIGname/number and invalid input.
 */
#define _GNU_SOURCE

#include <signal.h>
#include <stdio.h>
#include <string.h>

#include "sigtab.h"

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

int main(void)
{
    const sig_entry_t *t;
    size_t n = 0, i;
    static const char *first[] = {
        "TERM", "KILL", "HUP", "INT", "QUIT",
        "STOP", "CONT", "TSTP", "USR1", "USR2"
    };

    t = sig_table(&n);
    check(t != NULL && n >= 20, "sigtab: table populated");

    for (i = 0; i < sizeof first / sizeof first[0] && i < n; i++)
        check(strcmp(t[i].name, first[i]) == 0, "sigtab: menu order");

    check(sig_name(SIGTERM) && strcmp(sig_name(SIGTERM), "TERM") == 0,
          "sigtab: sig_name(TERM)");
    check(sig_name(SIGKILL) && strcmp(sig_name(SIGKILL), "KILL") == 0,
          "sigtab: sig_name(KILL)");
    check(sig_name(SIGWINCH) && strcmp(sig_name(SIGWINCH), "WINCH") == 0,
          "sigtab: sig_name(WINCH)");
    check(sig_name(0) == NULL, "sigtab: unknown signal name");

    check(sig_from_name("TERM") == SIGTERM, "sigtab: from name");
    check(sig_from_name("SIGTERM") == SIGTERM, "sigtab: from SIGname");
    check(sig_from_name("term") == SIGTERM, "sigtab: case-insensitive");
    check(sig_from_name("SigKill") == SIGKILL, "sigtab: mixed case");
    check(sig_from_name("15") == 15, "sigtab: from number");
    check(sig_from_name("1") == 1 && sig_from_name("64") == 64,
          "sigtab: numeric range 1..64");
    check(sig_from_name("09") == 9, "sigtab: leading zero number");
    check(sig_from_name("0") == -1 && sig_from_name("65") == -1,
          "sigtab: number out of range");
    check(sig_from_name("SIG") == -1, "sigtab: prefix without name");
    check(sig_from_name("nope") == -1, "sigtab: unknown name");
    check(sig_from_name("") == -1 && sig_from_name(NULL) == -1,
          "sigtab: empty input");

    for (i = 0; i < n; i++) {
        check(t[i].sig >= 1 && t[i].sig <= 64, "sigtab: signal in range");
        check(t[i].name != NULL && t[i].name[0] != '\0',
              "sigtab: signal has a name");
        check(t[i].desc != NULL && t[i].desc[0] != '\0',
              "sigtab: signal has a description");
    }

    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
