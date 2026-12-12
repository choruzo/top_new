/*
 * netproc.c - TCP traffic per process (see netproc.h). Stub: contract only.
 */
#include "netproc.h"

void netproc_update(proc_t *procs, size_t n, double now)
{
    size_t i;

    (void)now;
    for (i = 0; i < n; i++) {
        procs[i].net_rx = -1.0;
        procs[i].net_tx = -1.0;
    }
}

const char *netproc_status(void)
{
    return "not implemented";
}

void netproc_free(void)
{
}

int netproc_parse_diag(const void *buf, size_t len,
                       unsigned long *inodes, unsigned long long *rx,
                       unsigned long long *tx, int max)
{
    (void)buf; (void)len; (void)inodes; (void)rx; (void)tx; (void)max;
    return -1;
}
