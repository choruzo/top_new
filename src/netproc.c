/*
 * netproc.c - TCP traffic per process (see netproc.h).
 *
 * The inode -> pid map comes from /proc/<pid>/fd and is refreshed at most
 * every NETPROC_WALK_MIN seconds. That same walk reads /proc/net/tcp{,6},
 * which gives the exact 4-tuple of every active TCP socket; it is much
 * cheaper than a sock_diag dump and it is what the per-frame sampling uses.
 *
 * Profiling (2026-12) showed the dump's fixed cost is not the number of
 * sockets: the kernel walks the whole established hash table even when every
 * state is filtered out, so one dump per frame cost 8–15 ms on a 16-core box
 * with ~500 processes and a few hundred sockets, no matter what was asked.
 * Between walks the counters are therefore sampled with one batched
 * SOCK_DIAG_BY_FAMILY request per owned socket (an exact 4-tuple lookup,
 * O(1) per socket), which costs ~0.3 ms for 60 sockets. A full dump remains
 * as the fallback when /proc/net/tcp or the exact path fails, and it still
 * uses INET_DIAG_INFO only. Values and rates keep the documented meaning
 * (delta / elapsed time, first sample = 0).
 *
 * Only states that can move bytes are requested (ESTABLISHED, SYN_SENT,
 * SYN_RECV, FIN_WAIT1/2, CLOSE_WAIT, LAST_ACK, CLOSING). LISTEN never moves
 * application bytes; TIME_WAIT and CLOSE have no fd. A socket that goes to
 * TIME_WAIT between two samples loses that last partial delta: it has no fd
 * for the walk and is not sampled again, so the previous samples are kept
 * and the entry is dropped. This is the same sampling limitation the
 * first-sample rule has.
 *
 * Everything is table-based and reused: no allocation happens in steady
 * state, only when a table has to grow.
 */
#define _GNU_SOURCE

#include "netproc.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <unistd.h>

#include <linux/inet_diag.h>
#include <linux/netlink.h>
#include <linux/sock_diag.h>

#include "util.h"

/*
 * TCP states that can still move application bytes. LISTEN (10) is a
 * listening socket with an fd but no payload; TIME_WAIT (6) and CLOSE (7)
 * have no fd and cannot transfer data. SYN_RECV (3) request sockets usually
 * have no fd (the child does not exist yet), but include it for kernels that
 * expose it. The value is the bitmask the kernel expects in idiag_states.
 */
#define MTOP_TCP_STATES                                                    \
    ((1U << 1) | (1U << 2) | (1U << 3) | (1U << 4) | (1U << 5) |           \
     (1U << 8) | (1U << 9) | (1U << 11))

/* Requests per netlink batch (one sendmsg, all replies in one stream). */
#define MTOP_QUERY_BATCH 64

/* ------------------------------------------------------------------ */
/* kernel structures we need, without relying on the host's tcp.h     */
/* ------------------------------------------------------------------ */

/*
 * Prefix of struct tcp_info up to the two counters we use. The kernel only
 * appends fields, so these offsets are stable; the static assertions catch
 * an accidental layout change by the compiler.
 */
struct mtop_tcp_info {
    uint8_t state[8];
    uint32_t rto, ato, snd_mss, rcv_mss;
    uint32_t unacked, sacked, lost, retrans, fackets;
    uint32_t last_data_sent, last_ack_sent, last_data_recv, last_ack_recv;
    uint32_t pmtu, rcv_ssthresh, rtt, rttvar, snd_ssthresh, snd_cwnd;
    uint32_t advmss, reordering;
    uint32_t rcv_rtt, rcv_space, total_retrans;
    uint64_t pacing_rate, max_pacing_rate;
    uint64_t bytes_acked;
    uint64_t bytes_received;
};

_Static_assert(offsetof(struct mtop_tcp_info, bytes_acked) == 120,
               "tcp_info bytes_acked offset");
_Static_assert(offsetof(struct mtop_tcp_info, bytes_received) == 128,
               "tcp_info bytes_received offset");

struct mtop_rtattr {
    unsigned short rta_len;
    unsigned short rta_type;
};

#define MTOP_RTA_ALIGNTO 4U
#define MTOP_RTA_ALIGN(len) \
    (((len) + MTOP_RTA_ALIGNTO - 1U) & ~(MTOP_RTA_ALIGNTO - 1U))

/* ------------------------------------------------------------------ */
/* socket table: inode -> pid, counters and per-frame deltas          */
/* ------------------------------------------------------------------ */

typedef struct {
    unsigned long inode;
    int pid;                    /* 0: no process owns it (or unreadable) */
    int walk_pid;               /* lowest owner of the running fd walk    */
    unsigned char walk_seen;    /* seen by the running fd walk            */
    unsigned char seen;         /* sampled in this frame                  */
    unsigned char have_rx, have_tx;
    unsigned char rx_known, tx_known;
    unsigned char have_id;      /* id/family are usable for exact lookup  */
    unsigned char family;       /* AF_INET / AF_INET6 of the lookup key   */
    struct inet_diag_sockid id; /* exact lookup key from /proc/net/tcp    */
    unsigned long long last_rx, last_tx;
    double last_rx_at, last_tx_at;
    double rate_rx, rate_tx;
} sock_t;

/* An fd-walk socket inode that is not in the table yet. */
typedef struct {
    unsigned long inode;
    int pid;
} cand_t;

static sock_t *g_sock;
static size_t g_nsock, g_capsock;
static int *g_shash;             /* sock index + 1, 0 empty */
static size_t g_shcap;           /* power of two            */

static cand_t *g_cand;
static size_t g_ncand, g_capcand;

/* Active TCP sockets of this netns, read from /proc/net/tcp for one walk. */
typedef struct {
    unsigned long inode;
    unsigned char family;
    struct inet_diag_sockid id;
} tcp_ent_t;

static tcp_ent_t *g_tcp;
static size_t g_ntcp, g_captcp;

static int g_need_dump;          /* /proc/net/tcp or the exact path failed */
static int g_saw_socket;         /* the running walk found a socket fd     */

static int *g_pidx;              /* proc index + 1, 0 empty */
static size_t g_pcap;            /* power of two            */
static unsigned char *g_unk_rx, *g_unk_tx;
static size_t g_unkcap;

static int *g_denied;            /* pids whose fd directory is unreadable */
static size_t g_ndenied, g_capdenied;

static char g_root[MTOP_PATH_MAX];
static char g_status[64];
static double g_last_walk = -1e9;
static double g_dump_now;
static int g_nlfd = -1;
static unsigned int g_seq;

static int id_same(const sock_t *e, unsigned char family,
                   const struct inet_diag_sockid *id);

static void set_status(const char *s)
{
    snprintf(g_status, sizeof g_status, "%s", s ? s : "");
}

const char *netproc_status(void)
{
    return g_status;
}

static void free_tables(void)
{
    free(g_sock);
    g_sock = NULL;
    g_nsock = g_capsock = 0;

    free(g_shash);
    g_shash = NULL;
    g_shcap = 0;

    free(g_pidx);
    g_pidx = NULL;
    g_pcap = 0;

    free(g_unk_rx);
    free(g_unk_tx);
    g_unk_rx = g_unk_tx = NULL;
    g_unkcap = 0;

    free(g_denied);
    g_denied = NULL;
    g_ndenied = g_capdenied = 0;

    free(g_cand);
    g_cand = NULL;
    g_ncand = g_capcand = 0;

    free(g_tcp);
    g_tcp = NULL;
    g_ntcp = g_captcp = 0;

    g_last_walk = -1e9;
    g_need_dump = 0;
    g_saw_socket = 0;
}

void netproc_free(void)
{
    if (g_nlfd >= 0) {
        close(g_nlfd);
        g_nlfd = -1;
    }
    free_tables();
    g_root[0] = '\0';
    g_dump_now = 0.0;
    g_seq = 0;
    set_status("");
}

/* ------------------------------------------------------------------ */
/* hash helpers                                                        */
/* ------------------------------------------------------------------ */

static int grow_hash(size_t want, size_t *cap_out)
{
    size_t cap = 16;

    if (want > (SIZE_MAX / 2))
        return -1;
    while (cap < want) {
        if (cap > (SIZE_MAX / 2))
            return -1;
        cap <<= 1;
    }
    *cap_out = cap;
    return 0;
}

static size_t inode_slot(unsigned long inode)
{
    unsigned long long h = (unsigned long long)inode;

    h *= 0x9E3779B97F4A7C15ULL;
    h ^= h >> 33;
    return (size_t)h & (g_shcap - 1);
}

static void shash_rebuild(void)
{
    size_t i;

    if (!g_shcap)
        return;
    memset(g_shash, 0, g_shcap * sizeof *g_shash);
    for (i = 0; i < g_nsock; i++) {
        size_t h = inode_slot(g_sock[i].inode);

        while (g_shash[h])
            h = (h + 1) & (g_shcap - 1);
        g_shash[h] = (int)i + 1;
    }
}

static int shash_reserve(size_t n)
{
    size_t cap;
    int *p;

    if (n > SIZE_MAX / 2)
        return -1;
    if (g_shcap && n * 2 <= g_shcap)
        return 0;
    if (grow_hash(n * 2 + 1, &cap) != 0)
        return -1;
    p = realloc(g_shash, cap * sizeof *p);
    if (!p)
        return -1;
    g_shash = p;
    g_shcap = cap;
    shash_rebuild();
    return 0;
}

static sock_t *sock_find(unsigned long inode)
{
    size_t h;

    if (!g_shcap)
        return NULL;
    h = inode_slot(inode);
    for (;;) {
        int slot = g_shash[h];

        if (!slot)
            return NULL;
        if (g_sock[slot - 1].inode == inode)
            return &g_sock[slot - 1];
        h = (h + 1) & (g_shcap - 1);
    }
}

static sock_t *sock_get_or_add(unsigned long inode)
{
    size_t h;
    sock_t *e;

    e = sock_find(inode);
    if (e)
        return e;
    if (shash_reserve(g_nsock + 1) != 0)
        return NULL;
    if (g_nsock == g_capsock) {
        size_t cap;
        sock_t *p;

        if (g_capsock > SIZE_MAX / 2)
            return NULL;
        cap = g_capsock ? g_capsock * 2 : 64;
        if (cap > SIZE_MAX / sizeof *p)
            return NULL;
        p = realloc(g_sock, cap * sizeof *p);
        if (!p)
            return NULL;
        g_sock = p;
        g_capsock = cap;
    }
    e = &g_sock[g_nsock];
    memset(e, 0, sizeof *e);
    e->inode = inode;
    h = inode_slot(inode);
    while (g_shash[h])
        h = (h + 1) & (g_shcap - 1);
    g_shash[h] = (int)g_nsock + 1;
    g_nsock++;
    return e;
}

/* Drop sockets that no visible process owns after a walk. */
static void sock_prune_unwalked(void)
{
    size_t i, out = 0;
    int removed = 0;

    for (i = 0; i < g_nsock; i++) {
        if (!g_sock[i].walk_seen) {
            removed = 1;
            continue;
        }
        if (out != i)
            g_sock[out] = g_sock[i];
        out++;
    }
    g_nsock = out;
    if (removed)
        shash_rebuild();
}

/* Drop sockets that were not in the last successful dump. */
static void sock_gc(void)
{
    size_t i, out = 0;
    int removed = 0;

    for (i = 0; i < g_nsock; i++) {
        if (!g_sock[i].seen) {
            removed = 1;
            continue;
        }
        if (out != i)
            g_sock[out] = g_sock[i];
        out++;
    }
    g_nsock = out;
    if (removed)
        shash_rebuild();
}

static void apply_counters(sock_t *e, unsigned long long rx,
                           unsigned long long tx, double now)
{
    if (rx == ULLONG_MAX) {
        e->rx_known = 0;
        e->rate_rx = 0.0;
    } else {
        e->rx_known = 1;
        if (e->have_rx && rx >= e->last_rx && now > e->last_rx_at)
            e->rate_rx = (double)(rx - e->last_rx) / (now - e->last_rx_at);
        else
            e->rate_rx = 0.0;
        e->last_rx = rx;
        e->last_rx_at = now;
        e->have_rx = 1;
    }

    if (tx == ULLONG_MAX) {
        e->tx_known = 0;
        e->rate_tx = 0.0;
    } else {
        e->tx_known = 1;
        if (e->have_tx && tx >= e->last_tx && now > e->last_tx_at)
            e->rate_tx = (double)(tx - e->last_tx) / (now - e->last_tx_at);
        else
            e->rate_tx = 0.0;
        e->last_tx = tx;
        e->last_tx_at = now;
        e->have_tx = 1;
    }
}

/* ------------------------------------------------------------------ */
/* NETLINK_SOCK_DIAG parsing                                           */
/* ------------------------------------------------------------------ */

enum {
    DIAG_OK = 0,
    DIAG_MALFORMED = -1,
    DIAG_NLERROR = -2,
    DIAG_NOMEM = -3
};

typedef int (*diag_cb_t)(void *ctx, const struct inet_diag_msg *m,
                         unsigned long long rx, unsigned long long tx);

/* Read the byte counters out of an INET_DIAG_INFO attribute payload. */
static void tcp_info_bytes(const char *data, size_t len,
                           unsigned long long *rx, unsigned long long *tx)
{
    uint64_t v;

    *rx = *tx = ULLONG_MAX;
    if (len >= offsetof(struct mtop_tcp_info, bytes_acked) + sizeof v) {
        memcpy(&v, data + offsetof(struct mtop_tcp_info, bytes_acked), sizeof v);
        *tx = (unsigned long long)v;
    }
    if (len >= offsetof(struct mtop_tcp_info, bytes_received) + sizeof v) {
        memcpy(&v, data + offsetof(struct mtop_tcp_info, bytes_received),
               sizeof v);
        *rx = (unsigned long long)v;
    }
}

static int parse_attrs(const char *p, size_t len,
                       unsigned long long *rx, unsigned long long *tx)
{
    *rx = *tx = ULLONG_MAX;
    while (len >= sizeof(struct mtop_rtattr)) {
        struct mtop_rtattr ra;
        size_t alen, step;

        memcpy(&ra, p, sizeof ra);
        alen = ra.rta_len;
        if (alen < sizeof ra || alen > len)
            return -1;
        if (ra.rta_type == INET_DIAG_INFO && alen > sizeof ra)
            tcp_info_bytes(p + sizeof ra, alen - sizeof ra, rx, tx);
        step = MTOP_RTA_ALIGN(alen);
        if (step > len)
            step = len;             /* tolerate a missing final pad */
        p += step;
        len -= step;
    }
    return 0;
}

static int diag_parse(const void *buf, size_t len, diag_cb_t cb, void *ctx,
                      int *done, int *err)
{
    const char *p = buf;
    size_t rem = len;

    *done = 0;
    *err = 0;
    while (rem > 0) {
        struct nlmsghdr nh;
        size_t step;

        if (rem < sizeof nh)
            return DIAG_MALFORMED;
        memcpy(&nh, p, sizeof nh);
        if (nh.nlmsg_len < sizeof nh || (size_t)nh.nlmsg_len > rem)
            return DIAG_MALFORMED;

        if (nh.nlmsg_type == NLMSG_DONE) {
            *done = 1;
            return DIAG_OK;
        }
        if (nh.nlmsg_type == NLMSG_ERROR) {
            int e = 0;
            size_t pay = (size_t)nh.nlmsg_len - NLMSG_HDRLEN;

            if (pay < sizeof e)
                return DIAG_MALFORMED;
            memcpy(&e, p + NLMSG_HDRLEN, sizeof e);
            if (e == 0) {           /* plain ACK */
                *done = 1;
                return DIAG_OK;
            }
            *err = e < 0 ? -e : e;
            return DIAG_NLERROR;
        }
        if (nh.nlmsg_type == NLMSG_OVERRUN) {
            *err = ENOBUFS;
            return DIAG_NLERROR;
        }
        if (nh.nlmsg_type == SOCK_DIAG_BY_FAMILY) {
            size_t pay = (size_t)nh.nlmsg_len - NLMSG_HDRLEN;
            struct inet_diag_msg m;
            unsigned long long rx, tx;
            int r;

            if (pay < sizeof m)
                return DIAG_MALFORMED;
            memcpy(&m, p + NLMSG_HDRLEN, sizeof m);
            r = parse_attrs(p + NLMSG_HDRLEN + sizeof m,
                            pay - sizeof m, &rx, &tx);
            if (r != 0)
                return DIAG_MALFORMED;
            if (m.idiag_inode != 0) {
                r = cb(ctx, &m, rx, tx);
                if (r < 0)
                    return DIAG_NOMEM;
                if (r > 0)
                    return DIAG_OK;
            }
        }

        step = NLMSG_ALIGN((size_t)nh.nlmsg_len);
        if (step > rem)
            step = rem;             /* tolerate a missing final pad */
        p += step;
        rem -= step;
    }
    return DIAG_OK;
}

struct store_ctx {
    unsigned long *inodes;
    unsigned long long *rx, *tx;
    int max, n;
};

static int store_cb(void *ctx, const struct inet_diag_msg *m,
                    unsigned long long rx, unsigned long long tx)
{
    struct store_ctx *s = ctx;

    if (s->n >= s->max)
        return 1;
    s->inodes[s->n] = (unsigned long)m->idiag_inode;
    s->rx[s->n] = rx;
    s->tx[s->n] = tx;
    s->n++;
    return s->n >= s->max ? 1 : 0;
}

int netproc_parse_diag(const void *buf, size_t len,
                       unsigned long *inodes, unsigned long long *rx,
                       unsigned long long *tx, int max)
{
    struct store_ctx s;
    int done = 0, err = 0, rc;

    if (max < 0 || (!buf && len != 0))
        return -1;
    if (max > 0 && (!inodes || !rx || !tx))
        return -1;
    s.inodes = inodes;
    s.rx = rx;
    s.tx = tx;
    s.max = max;
    s.n = 0;
    rc = diag_parse(buf, len, store_cb, &s, &done, &err);
    if (rc != DIAG_OK)
        return -1;
    return s.n;
}

/* ------------------------------------------------------------------ */
/* netlink dump (fallback) and exact queries                           */
/* ------------------------------------------------------------------ */

static int ingest_cb(void *ctx, const struct inet_diag_msg *m,
                     unsigned long long rx, unsigned long long tx)
{
    sock_t *e;

    (void)ctx;
    e = sock_get_or_add((unsigned long)m->idiag_inode);
    if (!e)
        return -1;
    e->seen = 1;
    if (!id_same(e, m->idiag_family, &m->id)) {
        e->have_rx = e->have_tx = 0;
        e->rx_known = e->tx_known = 0;
    }
    e->have_id = 1;
    e->family = m->idiag_family;
    e->id = m->id;
    apply_counters(e, rx, tx, g_dump_now);
    return 0;
}

static int nl_open(void)
{
    struct timeval tv;

    if (g_nlfd >= 0)
        return 0;
    g_nlfd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_SOCK_DIAG);
    if (g_nlfd < 0)
        return -1;
    tv.tv_sec = 2;
    tv.tv_usec = 0;
    (void)setsockopt(g_nlfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    return 0;
}

/*
 * Ask for one family. An unsupported family (IPv6 disabled in the kernel)
 * is not fatal when lenient; the other family's sockets are still useful.
 */
static int dump_family(int family, int lenient)
{
    static _Alignas(8) char buf[65536];
    struct {
        struct nlmsghdr h;
        struct inet_diag_req_v2 r;
    } req;
    struct sockaddr_nl sa;
    ssize_t sn;

    memset(&req, 0, sizeof req);
    req.h.nlmsg_len = NLMSG_LENGTH(sizeof req.r);
    req.h.nlmsg_type = SOCK_DIAG_BY_FAMILY;
    req.h.nlmsg_flags = NLM_F_REQUEST | NLM_F_DUMP;
    req.h.nlmsg_seq = ++g_seq;
    req.r.sdiag_family = (unsigned char)family;
    req.r.sdiag_protocol = IPPROTO_TCP;
    req.r.idiag_ext = (unsigned char)(1U << (INET_DIAG_INFO - 1));
    req.r.idiag_states = MTOP_TCP_STATES;

    memset(&sa, 0, sizeof sa);
    sa.nl_family = AF_NETLINK;
    sn = sendto(g_nlfd, &req, req.h.nlmsg_len, 0,
                (struct sockaddr *)&sa, sizeof sa);
    if (sn < 0) {
        int e = errno;

        if (lenient && (e == EAFNOSUPPORT || e == EPROTONOSUPPORT))
            return 0;
        return -e;
    }
    if ((size_t)sn != (size_t)req.h.nlmsg_len)
        return -EIO;

    for (;;) {
        ssize_t n = recv(g_nlfd, buf, sizeof buf, 0);
        int done = 0, err = 0, rc;

        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -errno;
        }
        if (n == 0)
            return -EIO;
        rc = diag_parse(buf, (size_t)n, ingest_cb, NULL, &done, &err);
        if (rc == DIAG_NOMEM)
            return -ENOMEM;
        if (rc == DIAG_MALFORMED)
            return -EPROTO;
        if (rc == DIAG_NLERROR) {
            if (lenient && (err == EAFNOSUPPORT || err == EPROTONOSUPPORT))
                return 0;
            return err ? -err : -EIO;
        }
        if (done)
            return 0;
    }
}

/* ------------------------------------------------------------------ */
/* exact per-socket sampling                                           */
/* ------------------------------------------------------------------ */

static void sock_dead(sock_t *e)
{
    e->pid = 0;
    e->walk_pid = 0;
    e->have_id = 0;
    e->seen = 0;
    e->have_rx = e->have_tx = 0;
    e->rx_known = e->tx_known = 0;
    e->rate_rx = e->rate_tx = 0.0;
}

/*
 * One batched exact lookup: every request repeats a known socket id, so the
 * kernel answers with one SOCK_DIAG_BY_FAMILY or one NLMSG_ERROR each. The
 * reply's inode must still match: a reused 4-tuple after a rapid reconnect
 * is then a miss, not another process's traffic.
 */
static int query_batch(sock_t **batch, int n, double now)
{
    static _Alignas(8) char rbuf[65536];
    static _Alignas(8) unsigned char sbuf[MTOP_QUERY_BATCH * 80];
    struct sockaddr_nl sa;
    unsigned base;
    size_t off = 0;
    int i, answered = 0, first = 1;
    ssize_t sn;

    base = g_seq + 1U;
    if (base == 0)
        base = 1;
    for (i = 0; i < n; i++) {
        struct {
            struct nlmsghdr h;
            struct inet_diag_req_v2 r;
        } *q = (void *)(sbuf + off);

        memset(q, 0, sizeof *q);
        q->h.nlmsg_len = NLMSG_LENGTH(sizeof q->r);
        q->h.nlmsg_type = SOCK_DIAG_BY_FAMILY;
        q->h.nlmsg_flags = NLM_F_REQUEST;
        q->h.nlmsg_seq = base + (unsigned)i;
        q->r.sdiag_family = batch[i]->family;
        q->r.sdiag_protocol = IPPROTO_TCP;
        q->r.idiag_ext = (unsigned char)(1U << (INET_DIAG_INFO - 1));
        q->r.id = batch[i]->id;
        q->r.id.idiag_cookie[0] = INET_DIAG_NOCOOKIE;
        q->r.id.idiag_cookie[1] = INET_DIAG_NOCOOKIE;
        off += NLMSG_ALIGN(q->h.nlmsg_len);
    }
    g_seq = base + (unsigned)n - 1U;

    memset(&sa, 0, sizeof sa);
    sa.nl_family = AF_NETLINK;
    sn = sendto(g_nlfd, sbuf, off, 0, (struct sockaddr *)&sa, sizeof sa);
    if (sn < 0)
        return -errno;
    if ((size_t)sn != off)
        return -EIO;

    while (answered < n) {
        ssize_t rn = recv(g_nlfd, rbuf, sizeof rbuf,
                          first ? 0 : MSG_DONTWAIT);
        size_t rem;

        if (rn < 0) {
            if (errno == EINTR)
                continue;
            if (!first && (errno == EAGAIN || errno == EWOULDBLOCK))
                break;              /* replies are queued synchronously */
            return -errno;
        }
        if (rn == 0)
            break;
        first = 0;

        rem = (size_t)rn;
        while (rem >= sizeof(struct nlmsghdr)) {
            struct nlmsghdr nh;
            size_t step;
            unsigned idx;

            memcpy(&nh, rbuf + ((size_t)rn - rem), sizeof nh);
            if (nh.nlmsg_len < sizeof nh || (size_t)nh.nlmsg_len > rem)
                return -EPROTO;
            if (nh.nlmsg_seq < base ||
                (idx = nh.nlmsg_seq - base) >= (unsigned)n) {
                step = NLMSG_ALIGN((size_t)nh.nlmsg_len);
                rem -= step > rem ? rem : step;
                continue;           /* stale reply from an older batch */
            }
            if (nh.nlmsg_type == NLMSG_OVERRUN)
                return -ENOBUFS;
            if (nh.nlmsg_type == NLMSG_ERROR) {
                int err = 0;
                size_t pay = (size_t)nh.nlmsg_len - NLMSG_HDRLEN;

                if (pay >= sizeof err)
                    memcpy(&err, rbuf + ((size_t)rn - rem) + NLMSG_HDRLEN,
                           sizeof err);
                if (err == 0 || err == -ENOENT || err == -ESRCH)
                    sock_dead(batch[idx]);
                answered++;
            } else if (nh.nlmsg_type == SOCK_DIAG_BY_FAMILY) {
                size_t pay = (size_t)nh.nlmsg_len - NLMSG_HDRLEN;
                struct inet_diag_msg m;
                unsigned long long rx, tx;
                const char *p =
                    rbuf + ((size_t)rn - rem) + NLMSG_HDRLEN;

                if (pay < sizeof m)
                    return -EPROTO;
                memcpy(&m, p, sizeof m);
                if (parse_attrs(p + sizeof m, pay - sizeof m, &rx, &tx) != 0)
                    return -EPROTO;
                if ((unsigned long)m.idiag_inode == batch[idx]->inode) {
                    batch[idx]->seen = 1;
                    apply_counters(batch[idx], rx, tx, now);
                } else {
                    sock_dead(batch[idx]);
                }
                answered++;
            }
            step = NLMSG_ALIGN((size_t)nh.nlmsg_len);
            rem -= step > rem ? rem : step;
        }
    }
    return 0;
}

/* Sample every owned socket that has a usable id. */
static int query_sockets(double now)
{
    sock_t *batch[MTOP_QUERY_BATCH];
    size_t i = 0;

    while (i < g_nsock) {
        int n = 0;

        while (i < g_nsock && n < MTOP_QUERY_BATCH) {
            sock_t *e = &g_sock[i++];

            if (e->pid > 0 && e->have_id)
                batch[n++] = e;
        }
        if (n != 0 && query_batch(batch, n, now) != 0)
            return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* /proc/<pid>/fd walk                                                 */
/* ------------------------------------------------------------------ */

struct mtop_dirent64 {
    unsigned long long d_ino;
    long long d_off;
    unsigned short d_reclen;
    unsigned char d_type;
    char d_name[];
};

static int denied_add(int pid)
{
    if (g_ndenied == g_capdenied) {
        size_t cap;
        int *p;

        if (g_capdenied > SIZE_MAX / 2)
            return -1;
        cap = g_capdenied ? g_capdenied * 2 : 16;
        if (cap > SIZE_MAX / sizeof *p)
            return -1;
        p = realloc(g_denied, cap * sizeof *p);
        if (!p)
            return -1;
        g_denied = p;
        g_capdenied = cap;
    }
    g_denied[g_ndenied++] = pid;
    return 0;
}

static int socket_link_inode(const char *s, unsigned long *out)
{
    static const char prefix[] = "socket:[";
    char *end = NULL;
    unsigned long v;

    if (strncmp(s, prefix, sizeof prefix - 1) != 0)
        return 0;
    errno = 0;
    v = strtoul(s + sizeof prefix - 1, &end, 10);
    if (errno != 0 || end == s + sizeof prefix - 1 ||
        *end != ']' || end[1] != '\0')
        return 0;
    *out = v;
    return 1;
}

static int cand_add(unsigned long inode, int pid)
{
    if (g_ncand == g_capcand) {
        size_t cap;
        cand_t *p;

        if (g_capcand > SIZE_MAX / 2)
            return -1;
        cap = g_capcand ? g_capcand * 2 : 64;
        if (cap > SIZE_MAX / sizeof *p)
            return -1;
        p = realloc(g_cand, cap * sizeof *p);
        if (!p)
            return -1;
        g_cand = p;
        g_capcand = cap;
    }
    g_cand[g_ncand].inode = inode;
    g_cand[g_ncand].pid = pid;
    g_ncand++;
    return 0;
}

static int tcp_ent_add(unsigned long inode, int family, tcp_ent_t **out)
{
    tcp_ent_t *e;

    if (g_ntcp == g_captcp) {
        size_t cap;
        tcp_ent_t *p;

        if (g_captcp > SIZE_MAX / 2)
            return -1;
        cap = g_captcp ? g_captcp * 2 : 128;
        if (cap > SIZE_MAX / sizeof *p)
            return -1;
        p = realloc(g_tcp, cap * sizeof *p);
        if (!p)
            return -1;
        g_tcp = p;
        g_captcp = cap;
    }
    e = &g_tcp[g_ntcp++];
    memset(e, 0, sizeof *e);
    e->inode = inode;
    e->family = (unsigned char)family;
    *out = e;
    return 0;
}

static int parse_hex_u32(const char *s, size_t len, uint32_t *out)
{
    char buf[9];
    unsigned long v;

    if (len != 8)
        return -1;
    memcpy(buf, s, 8);
    buf[8] = '\0';
    v = strtoul(buf, NULL, 16);
    *out = (uint32_t)v;
    return 0;
}

/*
 * "ADDR:PORT" as printed by /proc/net/tcp{,6}. The address is the raw
 * little-endian value of the address bytes, so copying the parsed u32 into
 * the byte array gives the same layout as inet_diag_sockid (all supported
 * targets are little-endian; on a big-endian box the bytes are printed and
 * stored the same way too, because both use the same integer value).
 */
static int parse_addr(const char *tok, size_t len, unsigned char *out,
                      int family, unsigned short *port)
{
    const char *colon = memchr(tok, ':', len);
    char buf[9];
    size_t alen;
    int words, i;

    if (!colon)
        return -1;
    alen = (size_t)(colon - tok);
    if (family == AF_INET ? alen != 8 : alen != 32)
        return -1;
    if (len - alen - 1 == 0 || len - alen - 1 > 4)
        return -1;
    memcpy(buf, colon + 1, len - alen - 1);
    buf[len - alen - 1] = '\0';
    *port = (unsigned short)strtoul(buf, NULL, 16);

    words = family == AF_INET ? 1 : 4;
    for (i = 0; i < words; i++) {
        uint32_t x;

        if (parse_hex_u32(tok + (size_t)i * 8, 8, &x) != 0)
            return -1;
        memcpy(out + (size_t)i * 4, &x, 4);
    }
    return 0;
}

/*
 * One line of <proc_root>/net/tcp{,6}:
 *   sl local rem st tx:rx tr:tm retrnsmt uid timeout inode
 * Only active TCP states are kept; the id is the exact lookup key used
 * between walks. The header fails the %x conversion and is ignored.
 */
static void tcp_line(const char *line, int family)
{
    char local[48], rem[48];
    unsigned int state;
    unsigned long inode;
    unsigned short sport, dport;
    tcp_ent_t *e;

    if (sscanf(line, "%*s %47s %47s %x %*s %*s %*s %*s %*s %lu",
               local, rem, &state, &inode) != 4)
        return;
    if (inode == 0 || state >= 32 ||
        (MTOP_TCP_STATES & (1U << state)) == 0)
        return;
    if (family != AF_INET6)
        family = AF_INET;
    if (tcp_ent_add(inode, family, &e) != 0)
        return;
    if (parse_addr(local, strlen(local), (unsigned char *)e->id.idiag_src,
                   family, &sport) != 0 ||
        parse_addr(rem, strlen(rem), (unsigned char *)e->id.idiag_dst,
                   family, &dport) != 0) {
        g_ntcp--;
        return;
    }
    e->id.idiag_sport = htons(sport);
    e->id.idiag_dport = htons(dport);
    e->id.idiag_cookie[0] = INET_DIAG_NOCOOKIE;
    e->id.idiag_cookie[1] = INET_DIAG_NOCOOKIE;
}

static int scan_tcp_file(const char *rel, int family)
{
    char buf[8192];
    char line[512];
    size_t used = 0;
    int trunc = 0;
    int fd;

    fd = openat(proc_root_fd(), rel, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    for (;;) {
        ssize_t n = read(fd, buf, sizeof buf);
        ssize_t i;

        if (n < 0) {
            if (errno == EINTR)
                continue;
            close(fd);
            return -1;
        }
        if (n == 0)
            break;
        for (i = 0; i < n; i++) {
            char c = buf[i];

            if (c == '\n') {
                if (!trunc && used != 0) {
                    line[used] = '\0';
                    tcp_line(line, family);
                }
                used = 0;
                trunc = 0;
            } else if (used + 1 < sizeof line) {
                line[used++] = c;
            } else {
                trunc = 1;
            }
        }
    }
    if (!trunc && used != 0) {
        line[used] = '\0';
        tcp_line(line, family);
    }
    close(fd);
    return 0;
}

static int tcp_ent_cmp(const void *a, const void *b)
{
    const tcp_ent_t *x = a;
    const tcp_ent_t *y = b;

    return (x->inode > y->inode) - (x->inode < y->inode);
}

/*
 * Read this network namespace's active TCP sockets. /proc/net/tcp is much
 * cheaper than a full sock_diag dump (no tcp_info for every socket) and it
 * gives the 4-tuple the exact lookup needs. IPv6 may be absent: not an
 * error. Returns -1 only when /proc/net/tcp itself cannot be read.
 */
static int read_tcp_table(void)
{
    size_t i, out = 0;

    g_ntcp = 0;
    if (scan_tcp_file("net/tcp", AF_INET) != 0)
        return -1;
    (void)scan_tcp_file("net/tcp6", AF_INET6);
    if (g_ntcp < 2)
        return 0;
    qsort(g_tcp, g_ntcp, sizeof *g_tcp, tcp_ent_cmp);
    for (i = 0; i < g_ntcp; i++)
        if (out == 0 || g_tcp[i].inode != g_tcp[out - 1].inode)
            g_tcp[out++] = g_tcp[i];
    g_ntcp = out;
    return 0;
}

static const tcp_ent_t *tcp_find(unsigned long inode)
{
    size_t lo = 0, hi = g_ntcp;

    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;

        if (g_tcp[mid].inode < inode)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < g_ntcp && g_tcp[lo].inode == inode ? &g_tcp[lo] : NULL;
}

/*
 * True when the stored exact-lookup key still matches this family/tuple.
 * idiag_if and the cookie are not in /proc/net/tcp, so they are ignored;
 * the 4-tuple is what identifies a normal TCP connection.
 */
static int id_same(const sock_t *e, unsigned char family,
                   const struct inet_diag_sockid *id)
{
    return e->have_id && e->family == family &&
           e->id.idiag_sport == id->idiag_sport &&
           e->id.idiag_dport == id->idiag_dport &&
           memcmp(e->id.idiag_src, id->idiag_src,
                  sizeof e->id.idiag_src) == 0 &&
           memcmp(e->id.idiag_dst, id->idiag_dst,
                  sizeof e->id.idiag_dst) == 0;
}

static int id_matches(const sock_t *e, const tcp_ent_t *te)
{
    return id_same(e, te->family, &te->id);
}

/* Store a parsed id; an inode reused by a new connection starts at 0. */
static void sock_set_id(sock_t *e, const tcp_ent_t *te)
{
    if (id_matches(e, te))
        return;
    e->have_rx = e->have_tx = 0;
    e->rx_known = e->tx_known = 0;
    e->rate_rx = e->rate_tx = 0.0;
    e->family = te->family;
    e->id = te->id;
    e->have_id = 1;
}

/*
 * Account a socket found by the walk. A shared socket keeps its lowest pid.
 */
static int cand_own(const tcp_ent_t *te, int pid)
{
    sock_t *e = sock_get_or_add(te->inode);

    if (!e)
        return -1;
    sock_set_id(e, te);
    e->walk_seen = 1;
    if (e->walk_pid == 0 || pid < e->walk_pid)
        e->walk_pid = pid;
    return 0;
}

static int walk_fd_dir(int pid)
{
    static _Alignas(8) char buf[32768];
    char rel[64];
    int dfd;

    snprintf(rel, sizeof rel, "%d/fd", pid);
    dfd = openat(proc_root_fd(), rel, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd < 0) {
        if (errno == EACCES || errno == EPERM)
            return denied_add(pid);
        return 0;
    }

    for (;;) {
        long nread = syscall(SYS_getdents64, dfd, buf, sizeof buf);
        long off;

        if (nread < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (nread == 0)
            break;

        for (off = 0; off < nread; ) {
            const struct mtop_dirent64 *de = (const void *)(buf + off);
            size_t namelen;
            char target[64];
            ssize_t tl;
            unsigned long inode;
            sock_t *e;

            if (de->d_reclen < offsetof(struct mtop_dirent64, d_name) + 1 ||
                off + (long)de->d_reclen > nread)
                break;
            namelen = de->d_reclen - offsetof(struct mtop_dirent64, d_name);
            if (memchr(de->d_name, '\0', namelen) == NULL)
                break;
            off += de->d_reclen;

            if (!is_all_digits(de->d_name))
                continue;
            tl = readlinkat(dfd, de->d_name, target, sizeof target - 1);
            if (tl < 0) {
                if (errno == EACCES || errno == EPERM) {
                    close(dfd);
                    return denied_add(pid);
                }
                continue;           /* descriptor closed during the walk */
            }
            target[tl] = '\0';
            if (!socket_link_inode(target, &inode))
                continue;
            g_saw_socket = 1;

            e = sock_find(inode);
            if (e) {
                if (!e->walk_seen) {
                    e->walk_seen = 1;
                    e->walk_pid = 0;
                }
                /* A shared socket counts for the lowest pid. */
                if (e->walk_pid == 0 || pid < e->walk_pid)
                    e->walk_pid = pid;
            } else {
                /* Not a tracked TCP socket yet: remember it for later. */
                if (cand_add(inode, pid) != 0) {
                    close(dfd);
                    return -1;
                }
            }
        }
    }
    close(dfd);
    return 0;
}

static int denied_cmp(const void *a, const void *b)
{
    int x = *(const int *)a, y = *(const int *)b;

    return (x > y) - (x < y);
}

static int walk_fds(proc_t *procs, size_t n, double now)
{
    size_t i;
    int tcp_ok;

    g_ndenied = 0;
    g_ncand = 0;
    g_saw_socket = 0;
    for (i = 0; i < g_nsock; i++)
        g_sock[i].walk_seen = 0;

    for (i = 0; i < n; i++) {
        const proc_t *p = &procs[i];

        if (p->pid <= 0)
            continue;
        /* Thread entries share the owner's sockets: walk only the tgid row. */
        if (p->tgid > 0 && p->tgid != p->pid)
            continue;
        /* A kernel thread or a zombie cannot hold a socket fd. */
        if (p->flags & PROC_F_KTHREAD)
            continue;
        if (p->state == 'Z' || p->state == 'X')
            continue;
        if (walk_fd_dir(p->pid) != 0)
            return -1;
    }

    /*
     * /proc/net/tcp gives the 4-tuple of every active TCP socket, which is
     * what the exact lookup needs. Reading it only when the walk saw a
     * socket keeps a host without network sockets completely free.
     */
    tcp_ok = g_saw_socket ? read_tcp_table() == 0 : 1;
    if (!tcp_ok) {
        /* No cheap ids: ask the kernel for a full dump this frame. */
        g_need_dump = 1;
        for (i = 0; i < g_ncand; i++) {
            sock_t *e = sock_get_or_add(g_cand[i].inode);

            if (!e)
                return -1;
            e->have_id = 0;
            e->have_rx = e->have_tx = 0;
            e->walk_seen = 1;
            if (e->walk_pid == 0 || g_cand[i].pid < e->walk_pid)
                e->walk_pid = g_cand[i].pid;
        }
    } else {
        for (i = 0; i < g_ncand; i++) {
            const tcp_ent_t *te = tcp_find(g_cand[i].inode);

            if (te && cand_own(te, g_cand[i].pid) != 0)
                return -1;
        }
    }
    g_ncand = 0;

    /*
     * Apply this walk's owners. Entries whose inode is no longer an active
     * TCP socket (closed, TIME_WAIT) stop being sampled. A socket that had
     * no owner before, or whose id changed (inode reuse), starts at 0.
     */
    for (i = 0; i < g_nsock; i++) {
        sock_t *e = &g_sock[i];

        if (!e->walk_seen) {
            e->pid = 0;
            continue;
        }
        if (tcp_ok) {
            const tcp_ent_t *te = tcp_find(e->inode);

            if (!te) {
                /* No longer an active TCP socket: stop sampling and prune. */
                e->pid = 0;
                e->walk_seen = 0;
                continue;
            }
            /*
             * A known socket whose exact lookup failed last frame gets one
             * full dump: it may need the ifindex that /proc/net/tcp lacks
             * (SO_BINDTODEVICE). New candidates already carry their id.
             */
            if (!e->have_id)
                g_need_dump = 1;
            sock_set_id(e, te);
        } else if (!e->have_id) {
            g_need_dump = 1;
        }
        if (e->pid == 0 && e->walk_pid > 0)
            e->have_rx = e->have_tx = 0;
        if (e->pid != e->walk_pid)
            e->pid = e->walk_pid;
    }
    sock_prune_unwalked();

    if (g_ndenied > 1)
        qsort(g_denied, g_ndenied, sizeof *g_denied, denied_cmp);
    g_last_walk = now;
    return 0;
}

static int denied_has(int pid)
{
    if (g_ndenied == 0)
        return 0;
    return bsearch(&pid, g_denied, g_ndenied, sizeof *g_denied,
                   denied_cmp) != NULL;
}

/* ------------------------------------------------------------------ */
/* per-frame aggregation                                               */
/* ------------------------------------------------------------------ */

static int prepare_procs(proc_t *procs, size_t n)
{
    size_t i, need = 16;

    if (n > SIZE_MAX / 2)
        return -1;
    while (need < n * 2 + 1) {
        if (need > SIZE_MAX / 2)
            return -1;
        need <<= 1;
    }
    if (need > g_pcap) {
        int *p = realloc(g_pidx, need * sizeof *p);

        if (!p)
            return -1;
        g_pidx = p;
        g_pcap = need;
    }
    memset(g_pidx, 0, g_pcap * sizeof *g_pidx);

    if (n > g_unkcap) {
        unsigned char *r = realloc(g_unk_rx, n);
        unsigned char *t;

        if (!r)
            return -1;
        g_unk_rx = r;
        t = realloc(g_unk_tx, n);
        if (!t)
            return -1;
        g_unk_tx = t;
        g_unkcap = n;
    }
    if (n != 0) {
        memset(g_unk_rx, 0, n);
        memset(g_unk_tx, 0, n);
    }

    for (i = 0; i < n; i++) {
        procs[i].net_rx = -1.0;
        procs[i].net_tx = -1.0;
        if (procs[i].pid <= 0)
            continue;
        if (procs[i].tgid > 0 && procs[i].tgid != procs[i].pid)
            continue;               /* only the tgid row carries figures */
        procs[i].net_rx = 0.0;
        procs[i].net_tx = 0.0;
        {
            size_t h = ((unsigned)procs[i].pid * 2654435761u) &
                       (g_pcap - 1);

            while (g_pidx[h])
                h = (h + 1) & (g_pcap - 1);
            g_pidx[h] = (int)i + 1;
        }
    }
    return 0;
}

static int proc_index(const proc_t *procs, int pid)
{
    size_t h;

    if (!g_pcap)
        return -1;
    h = ((unsigned)pid * 2654435761u) & (g_pcap - 1);
    for (;;) {
        int slot = g_pidx[h];

        if (!slot)
            return -1;
        if (procs[slot - 1].pid == pid)
            return slot - 1;
        h = (h + 1) & (g_pcap - 1);
    }
}

static void aggregate(proc_t *procs, size_t n)
{
    size_t i;

    for (i = 0; i < g_nsock; i++) {
        const sock_t *e = &g_sock[i];
        int idx;

        if (!e->seen || e->pid <= 0)
            continue;
        idx = proc_index(procs, e->pid);
        if (idx < 0)
            continue;
        if (e->rx_known)
            procs[idx].net_rx += e->rate_rx;
        else
            g_unk_rx[idx] = 1;
        if (e->tx_known)
            procs[idx].net_tx += e->rate_tx;
        else
            g_unk_tx[idx] = 1;
    }

    for (i = 0; i < n; i++) {
        if (procs[i].pid <= 0)
            continue;
        if (procs[i].tgid > 0 && procs[i].tgid != procs[i].pid)
            continue;
        if (denied_has(procs[i].pid)) {
            procs[i].net_rx = -1.0;
            procs[i].net_tx = -1.0;
        } else {
            if (g_unk_rx[i])
                procs[i].net_rx = -1.0;
            if (g_unk_tx[i])
                procs[i].net_tx = -1.0;
        }
    }
}

static void all_unknown(proc_t *procs, size_t n)
{
    size_t i;

    for (i = 0; i < n; i++) {
        procs[i].net_rx = -1.0;
        procs[i].net_tx = -1.0;
    }
}

/* ------------------------------------------------------------------ */
/* public entry points                                                 */
/* ------------------------------------------------------------------ */

void netproc_update(proc_t *procs, size_t n, double now)
{
    const char *root;
    int rc;

    if (!procs)
        n = 0;

    if (!proc_root_is_procfs()) {
        if (g_root[0] || g_sock) {
            free_tables();
            g_root[0] = '\0';
        }
        if (g_nlfd >= 0) {
            close(g_nlfd);
            g_nlfd = -1;
        }
        set_status("fixture root");
        all_unknown(procs, n);
        return;
    }

    root = proc_root();
    if (strcmp(g_root, root) != 0) {
        free_tables();
        snprintf(g_root, sizeof g_root, "%s", root);
    }

    if (n == 0) {
        set_status("");
        return;
    }
    if (nl_open() != 0) {
        set_status("netlink unavailable");
        all_unknown(procs, n);
        return;
    }

    {
        size_t i;

        for (i = 0; i < g_nsock; i++)
            g_sock[i].seen = 0;
    }

    /*
     * The walk runs first: it assigns owners, reads the active TCP ids from
     * /proc/net/tcp and notices when an inode now belongs to another
     * connection. Only if that file cannot be read does a full dump run.
     */
    if (now - g_last_walk >= NETPROC_WALK_MIN ||
        g_last_walk < 0.0) {
        if (walk_fds(procs, n, now) != 0) {
            set_status("out of memory");
            all_unknown(procs, n);
            return;
        }
    }

    {
        int dumped = 0;

        if (g_need_dump) {
            g_dump_now = now;
            rc = dump_family(AF_INET, 0);
            if (rc == 0)
                rc = dump_family(AF_INET6, 1);
            if (rc != 0) {
                if (rc == -ENOMEM)
                    set_status("out of memory");
                else
                    set_status("netlink dump failed");
                all_unknown(procs, n);
                return;
            }
            sock_gc();
            g_need_dump = 0;
            dumped = 1;
        }
        if (!dumped && query_sockets(now) != 0) {
            /*
             * The exact path broke: drop the socket and let the next frame
             * try a full dump instead of showing zeroes forever.
             */
            g_need_dump = 1;
            if (g_nlfd >= 0) {
                close(g_nlfd);
                g_nlfd = -1;
            }
            set_status("netlink query failed");
            all_unknown(procs, n);
            return;
        }
    }

    if (prepare_procs(procs, n) != 0) {
        set_status("out of memory");
        all_unknown(procs, n);
        return;
    }
    aggregate(procs, n);
    set_status("");
}

/* ------------------------------------------------------------------ */
/* test hooks                                                          */
/* ------------------------------------------------------------------ */

void netproc_test_reset(void)
{
    netproc_free();
}

int netproc_test_frame(proc_t *procs, size_t n,
                       const unsigned long *inodes,
                       const unsigned long long *rx,
                       const unsigned long long *tx,
                       const int *pids, size_t nsock, double now)
{
    size_t i;

    if ((!procs && n != 0) || (nsock != 0 && (!inodes || !rx || !tx || !pids)))
        return -1;

    for (i = 0; i < g_nsock; i++)
        g_sock[i].seen = 0;

    for (i = 0; i < nsock; i++) {
        sock_t *e;

        if (inodes[i] == 0)
            continue;
        e = sock_get_or_add(inodes[i]);
        if (!e)
            return -1;
        e->seen = 1;
        e->pid = pids[i] > 0 ? pids[i] : 0;
        apply_counters(e, rx[i], tx[i], now);
    }
    sock_gc();
    g_ndenied = 0;

    if (prepare_procs(procs, n) != 0)
        return -1;
    aggregate(procs, n);
    set_status("");
    return 0;
}
