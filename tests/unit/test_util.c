/*
 * test_util.c - unit tests for user_lookup(): numeric uids, the current user
 * by name and invalid input.
 */
#define _GNU_SOURCE

#include <pwd.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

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

int main(void)
{
    uid_t uid = (uid_t)-1;
    struct passwd *pw = getpwuid(getuid());

    check(user_lookup("0", &uid) == 0 && uid == 0, "numeric uid 0");
    check(user_lookup("1000", &uid) == 0 && uid == 1000,
          "numeric uid 1000");
    check(user_lookup("", &uid) != 0, "empty user rejected");
    check(user_lookup(NULL, &uid) != 0, "NULL user rejected");
    check(user_lookup("12x", &uid) != 0, "malformed number rejected");
    check(user_lookup("999999999999999999999", &uid) != 0,
          "out-of-range number rejected");
    check(user_lookup("mtop-no-such-user-xyzzy", &uid) != 0,
          "missing account rejected");

    if (pw != NULL) {
        uid = (uid_t)-1;
        check(user_lookup(pw->pw_name, &uid) == 0 && uid == getuid(),
              "current user by name");
    }

    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
