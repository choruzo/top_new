/*
 * fuzz_config.c - libFuzzer/replay harness for the mtoprc parser: whole-file
 * config_load() (quotes, escapes, color.<role> lines) and config_set() with
 * arbitrary keys and values.
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "config.h"

#define FUZZ_MAX_INPUT 8192
static char g_path[] = "/tmp/mtop-fuzz-config-XXXXXX";
static int g_fd = -1;
static char g_buf[FUZZ_MAX_INPUT + 1];

void fuzz_config_init(void)
{
    char tmpl[sizeof g_path];

    memcpy(tmpl, g_path, sizeof g_path);
    g_fd = mkstemp(tmpl);
    if (g_fd < 0) {
        perror("mkstemp");
        exit(1);
    }
    memcpy(g_path, tmpl, sizeof g_path);
}

int fuzz_config_one(const uint8_t *data, size_t size)
{
    config_t c;
    char err[512];
    char *eq;

    if (size > FUZZ_MAX_INPUT)
        size = FUZZ_MAX_INPUT;
    memcpy(g_buf, data, size);
    g_buf[size] = '\0';

    if (ftruncate(g_fd, 0) != 0 || lseek(g_fd, 0, SEEK_SET) < 0)
        return 0;
    if (write(g_fd, data, size) != (ssize_t)size)
        return 0;

    config_defaults(&c);
    (void)config_load(&c, g_path, err, sizeof err);

    /* Also hit config_set() directly with a key/value split on the first '='. */
    eq = strchr(g_buf, '=');
    if (eq) {
        *eq = '\0';
        (void)config_set(&c, g_buf, eq + 1, err, sizeof err);
    }
    return 0;
}

#ifdef FUZZ_LIBFUZZER
int LLVMFuzzerInitialize(int *argc, char ***argv)
{
    (void)argc;
    (void)argv;
    fuzz_config_init();
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    return fuzz_config_one(data, size);
}
#endif
