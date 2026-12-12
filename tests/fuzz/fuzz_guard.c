/*
 * fuzz_guard.c - libFuzzer/replay harness for the guard rule parser.
 *
 * Properties:
 *   - guard_check() and guard_add() never crash or read out of bounds.
 *   - A rule guard_check() accepts is also accepted by guard_add()
 *     (except for runtime conditions, which the fixture root avoids).
 *   - The normalised rule text (guard_info_t.text) parses again.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "guard.h"
#include "util.h"

#define FUZZ_MAX_INPUT 4096
static char g_text[FUZZ_MAX_INPUT + 1];

void fuzz_guard_init(void)
{
    /* A plain directory (not procfs) makes guard_add() skip the runtime
     * memory-PSI probe, so check() and add() see the same syntax. */
    proc_root_set("tests/fuzz/fixtures/proc");
}

int fuzz_guard_one(const uint8_t *data, size_t size)
{
    char err[256];
    int idx;

    if (size > FUZZ_MAX_INPUT)
        size = FUZZ_MAX_INPUT;
    memcpy(g_text, data, size);
    g_text[size] = '\0';

    if (guard_check(g_text, err, sizeof err) != 0)
        return 0;

    idx = guard_add(g_text, err, sizeof err);
    if (idx < 0) {
        fprintf(stderr, "guard_add rejected a rule guard_check accepted: %s\n",
                err);
        abort();
    }

    {
        guard_info_t info;

        if (guard_info(idx, &info) == 0) {
            if (guard_check(info.text, err, sizeof err) != 0) {
                fprintf(stderr, "normalised rule does not reparse: %s\n  %s\n",
                        info.text, err);
                abort();
            }
        }
    }
    guard_remove(idx);
    return 0;
}

#ifdef FUZZ_LIBFUZZER
int LLVMFuzzerInitialize(int *argc, char ***argv)
{
    (void)argc;
    (void)argv;
    fuzz_guard_init();
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    return fuzz_guard_one(data, size);
}
#endif
