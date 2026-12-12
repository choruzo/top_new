/*
 * fuzz_proc.c - libFuzzer/replay harness for the /proc line parsers that read
 * untrusted kernel text: stat (with an arbitrary comm), statm, cmdline and
 * the mountinfo/mounts hidepid check.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "cmdline.h"
#include "proc.h"
#include "snapshot.h"

#define FUZZ_MAX_INPUT 8192
static char g_buf[FUZZ_MAX_INPUT + 2];

void fuzz_proc_init(void)
{
}

int fuzz_proc_one(const uint8_t *data, size_t size)
{
    proc_t p;
    unsigned long long a, b, c;

    if (size > FUZZ_MAX_INPUT)
        size = FUZZ_MAX_INPUT;
    memcpy(g_buf, data, size);
    g_buf[size] = '\0';

    memset(&p, 0, sizeof p);
    (void)proc_parse_stat_line(g_buf, &p, &a);
    (void)proc_parse_statm_line(g_buf, &a, &b, &c);
    (void)snapshot_mount_line_hidepid(g_buf);

    /* cmdline_sanitize() works in place and always terminates the text. */
    memcpy(g_buf, data, size);
    g_buf[size] = '\0';
    (void)cmdline_sanitize(g_buf, size);

    return 0;
}

#ifdef FUZZ_LIBFUZZER
int LLVMFuzzerInitialize(int *argc, char ***argv)
{
    (void)argc;
    (void)argv;
    fuzz_proc_init();
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    return fuzz_proc_one(data, size);
}
#endif
