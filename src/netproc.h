/*
 * netproc.h - 1.1: network traffic per process, TCP only, without root or
 * eBPF. One NETLINK_SOCK_DIAG dump (IPv4 + IPv6, all TCP states with data)
 * gives each socket's inode and its tcp_info byte counters
 * (tcpi_bytes_received, tcpi_bytes_acked); the socket inodes of a process
 * come from its /proc/<pid>/fd links ("socket:[N]"). Per process:
 * rate = sum of the counter deltas of its sockets / elapsed time.
 *
 * Limits, said in the docs and the column help: TCP only (no UDP/QUIC);
 * other users' processes need root (their fd links are unreadable: -1);
 * a socket shared by several processes counts for the lowest pid; the
 * first frame after a socket appears counts from 0, so a long-lived
 * connection does not show its whole history as one spike (its first
 * sample only sets the baseline).
 *
 * Cost: only when PROC_NEED_NET is asked for (net_rx / net_tx columns or
 * a guard rule). The fd walk is the expensive part, so it is spaced out
 * like the smaps pass: at most one full walk per NETPROC_WALK_MIN seconds;
 * each walk also reads /proc/net/tcp{,6} for the 4-tuple of every owned
 * socket, and between walks the socket->pid map is reused and only exact
 * SOCK_DIAG_BY_FAMILY queries for those sockets run (batches of 64), which
 * costs well under a millisecond; a full dump of the active TCP states is
 * the fallback when that path fails. No allocation per frame in steady state (tables grow and are
 * reused). Netlink unavailable (old kernel, seccomp, --proc-root
 * fixture) -> every value -1 and netproc_status() says why.
 */
#ifndef MTOP_NETPROC_H
#define MTOP_NETPROC_H

#include <stddef.h>

#include "proc.h"

#define NETPROC_WALK_MIN 2.0

/*
 * Fill net_rx / net_tx (bytes/s, -1 unknown) of every entry of procs
 * (thread entries get their owner process's figures only on the tgid row;
 * other threads -1). now = mono() seconds. Call once per frame after the
 * scan, only when PROC_NEED_NET is set.
 */
void netproc_update(proc_t *procs, size_t n, double now);

/* "" when working, else a short English reason ("netlink unavailable",
 * "fixture root"). */
const char *netproc_status(void);

/* Free the tables (exit, tests). */
void netproc_free(void);

/* Test hook: parse one buffer of NETLINK_SOCK_DIAG replies (nlmsghdr
 * stream) into (inode, rx, tx) triples. Returns the count, -1 on a
 * malformed buffer or an NLMSG_ERROR. rx/tx are ULLONG_MAX when the
 * tcp_info attribute is missing or too short for that counter. */
int netproc_parse_diag(const void *buf, size_t len,
                       unsigned long *inodes, unsigned long long *rx,
                       unsigned long long *tx, int max);

/*
 * Test hooks for the inode map and the per-socket deltas, without netlink or
 * /proc: feed one synthetic frame with explicit inode -> pid owners. The
 * first sample of a socket only sets the baseline (rate 0), like the real
 * collector. netproc_test_reset() clears every table.
 */
void netproc_test_reset(void);
int netproc_test_frame(proc_t *procs, size_t n,
                       const unsigned long *inodes,
                       const unsigned long long *rx,
                       const unsigned long long *tx,
                       const int *pids, size_t nsock, double now);

#endif /* MTOP_NETPROC_H */
