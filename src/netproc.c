/*
 * netproc.c - TCP traffic per process (see netproc.h).
 *
 * One NETLINK_SOCK_DIAG dump per frame gives every TCP socket's inode and,
 * when the kernel is new enough, its byte counters. The inode -> pid map
 * comes from /proc/<pid>/fd and is refreshed at most every
 * NETPROC_WALK_MIN seconds; the other frames reuse it.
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
    unsigned long walk_gen;     /* last fd walk that saw this inode       */
    unsigned char seen;         /* in the current netlink dump           */
    unsigned char have_rx, have_tx;
    unsigned char rx_known, tx_known;
    unsigned long long last_rx, last_tx;
    double last_rx_at, last_tx_at;
    double rate_rx, rate_tx;
} sock_t;

static sock_t *g_sock;
static size_t g_nsock, g_capsock;
static int *g_shash;             /* sock index + 1, 0 empty */
static size_t g_shcap;           /* power of two            */
static unsigned long g_walk_gen;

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

    g_walk_gen = 0;
    g_last_walk = -1e9;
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

typedef int (*diag_cb_t)(void *ctx, unsigned long inode,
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
                r = cb(ctx, (unsigned long)m.idiag_inode, rx, tx);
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

static int store_cb(void *ctx, unsigned long inode,
                    unsigned long long rx, unsigned long long tx)
{
    struct store_ctx *s = ctx;

    if (s->n >= s->max)
        return 1;
    s->inodes[s->n] = inode;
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
/* netlink dump                                                        */
/* ------------------------------------------------------------------ */

static int ingest_cb(void *ctx, unsigned long inode,
                     unsigned long long rx, unsigned long long tx)
{
    sock_t *e;

    (void)ctx;
    if (inode == 0)
        return 0;
    e = sock_get_or_add(inode);
    if (!e)
        return -1;
    e->seen = 1;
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
    req.r.idiag_states = ~0U;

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

static int walk_fd_dir(int pid, unsigned long gen)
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

            e = sock_find(inode);
            if (!e)
                continue;           /* not a TCP socket of the last dump */
            if (e->walk_gen != gen) {
                e->walk_gen = gen;
                e->pid = 0;
            }
            /* A shared socket counts for the lowest pid. */
            if (e->pid == 0 || pid < e->pid)
                e->pid = pid;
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

    g_walk_gen++;
    if (g_walk_gen == 0)
        g_walk_gen = 1;
    g_ndenied = 0;

    for (i = 0; i < n; i++) {
        const proc_t *p = &procs[i];

        if (p->pid <= 0)
            continue;
        /* Thread entries share the owner's sockets: walk only the tgid row. */
        if (p->tgid > 0 && p->tgid != p->pid)
            continue;
        if (walk_fd_dir(p->pid, g_walk_gen) != 0)
            return -1;
    }

    for (i = 0; i < g_nsock; i++)
        if (g_sock[i].walk_gen != g_walk_gen)
            g_sock[i].pid = 0;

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

    if (now - g_last_walk >= NETPROC_WALK_MIN ||
        g_last_walk < 0.0) {
        if (walk_fds(procs, n, now) != 0) {
            set_status("out of memory");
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
        e->walk_gen = g_walk_gen;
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
