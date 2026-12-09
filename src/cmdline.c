/*
 * cmdline.c - STUB for the phase 2 contract in cmdline.h: no cache, always
 * NULL (callers show comm). The data side replaces this file.
 */
#include "cmdline.h"

const char *cmdline_get(int pid, unsigned long long starttime)
{
    (void)pid; (void)starttime;
    return NULL;
}

void cmdline_gc(const proc_t *procs, size_t n)
{
    (void)procs; (void)n;
}

void cmdline_free(void)
{
}
