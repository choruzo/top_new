/*
 * fuzz_layout.c - libFuzzer/replay harness for the layout expression parser.
 *
 * For every accepted expression, layout_to_string() must succeed and the
 * produced text must parse back to the same text (parse/to_string round trip).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "layout.h"

#define FUZZ_MAX_INPUT 4096
static char g_expr[FUZZ_MAX_INPUT + 1];

void fuzz_layout_init(void)
{
}

static void round_trip(void)
{
    char err[512], t1[4096], t2[4096];

    if (layout_to_string(t1, sizeof t1) != 0) {
        fprintf(stderr, "layout_to_string failed for an accepted layout\n");
        abort();
    }
    if (layout_parse(t1, err, sizeof err) != 0) {
        fprintf(stderr, "layout_to_string output does not parse: %s\n", err);
        abort();
    }
    if (layout_to_string(t2, sizeof t2) != 0) {
        fprintf(stderr, "second layout_to_string failed\n");
        abort();
    }
    if (strcmp(t1, t2) != 0) {
        fprintf(stderr, "layout round trip changed the tree:\n  %s\n  %s\n",
                t1, t2);
        abort();
    }
}

int fuzz_layout_one(const uint8_t *data, size_t size)
{
    char err[512];

    if (size > FUZZ_MAX_INPUT)
        size = FUZZ_MAX_INPUT;
    memcpy(g_expr, data, size);
    g_expr[size] = '\0';

    if (layout_parse(g_expr, err, sizeof err) == 0)
        round_trip();
    return 0;
}

#ifdef FUZZ_LIBFUZZER
int LLVMFuzzerInitialize(int *argc, char ***argv)
{
    (void)argc;
    (void)argv;
    fuzz_layout_init();
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    return fuzz_layout_one(data, size);
}
#endif
