/*
 * test_netproc.c - sock_diag parsing (full, short and truncated tcp_info,
 * NLMSG_ERROR, NLMSG_DONE) and the inode map / delta logic through the
 * netproc test hook. No netlink or /proc is used by those cases.
 */
#define _GNU_SOURCE

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <linux/inet_diag.h>
#include <linux/netlink.h>
#include <linux/sock_diag.h>
#include <linux/tcp.h>

#include "netproc.h"
#include "proc.h"
#include "util.h"

static int checks, failures;

static void check(int yes, const char *name)
{
    checks++;
    if (yes) {
        printf("ok   %s\n", name);
    } else {
        printf("FAIL %s\n", name);
        failures++;
    }
}

static size_t align4(size_t n)
{
    return (n + 3u) & ~(size_t)3u;
}

typedef struct {
    _Alignas(8) unsigned char buf[8192];
    size_t len;
} mbuf_t;

static struct nlmsghdr *msg_header(mbuf_t *b, size_t at)
{
    return (struct nlmsghdr *)(void *)(b->buf + at);
}

/* Append SOCK_DIAG_BY_FAMILY for one socket. info_len is the tcp_info bytes
 * the kernel "returned"; 0 means no INET_DIAG_INFO attribute at all. */
static size_t add_socket_msg(mbuf_t *b, unsigned long inode,
                             unsigned long long rx, unsigned long long tx,
                             size_t info_len)
{
    size_t start = b->len;
    size_t base = NLMSG_LENGTH(sizeof(struct inet_diag_msg));
    size_t total = base;
    struct nlmsghdr *h;
    struct inet_diag_msg *m;
    struct tcp_info ti;

    if (info_len != 0)
        total += align4(sizeof(unsigned short) * 2u + info_len);
    if (start + total > sizeof b->buf)
        abort();

    memset(b->buf + start, 0, total);
    h = msg_header(b, start);
    h->nlmsg_len = (unsigned int)total;
    h->nlmsg_type = SOCK_DIAG_BY_FAMILY;
    h->nlmsg_seq = 1;
    m = (struct inet_diag_msg *)(void *)(b->buf + start + NLMSG_HDRLEN);
    m->idiag_family = AF_INET;
    m->idiag_inode = (unsigned int)inode;

    if (info_len != 0) {
        unsigned short *rta = (unsigned short *)(void *)
            (b->buf + start + base);
        size_t copy = info_len < sizeof ti ? info_len : sizeof ti;

        rta[0] = (unsigned short)(sizeof(unsigned short) * 2u + info_len);
        rta[1] = INET_DIAG_INFO;
        memset(&ti, 0, sizeof ti);
        ti.tcpi_bytes_acked = tx;
        ti.tcpi_bytes_received = rx;
        memcpy((unsigned char *)rta + sizeof(unsigned short) * 2u,
               &ti, copy);
    }
    b->len = start + total;
    return total;
}

static void add_done(mbuf_t *b)
{
    size_t start = b->len;
    struct nlmsghdr *h;

    if (start + NLMSG_LENGTH(0) > sizeof b->buf)
        abort();
    memset(b->buf + start, 0, NLMSG_LENGTH(0));
    h = msg_header(b, start);
    h->nlmsg_len = NLMSG_LENGTH(0);
    h->nlmsg_type = NLMSG_DONE;
    h->nlmsg_seq = 1;
    b->len = start + NLMSG_LENGTH(0);
}

static void add_error(mbuf_t *b, int err)
{
    size_t start = b->len;
    struct nlmsghdr *h;
    int *e;

    if (start + NLMSG_LENGTH(sizeof err) > sizeof b->buf)
        abort();
    memset(b->buf + start, 0, NLMSG_LENGTH(sizeof err));
    h = msg_header(b, start);
    h->nlmsg_len = NLMSG_LENGTH(sizeof err);
    h->nlmsg_type = NLMSG_ERROR;
    h->nlmsg_seq = 1;
    e = (int *)(void *)(b->buf + start + NLMSG_HDRLEN);
    *e = err;
    b->len = start + NLMSG_LENGTH(sizeof err);
}

static void parse_cases(void)
{
    mbuf_t b;
    unsigned long ino[4];
    unsigned long long rx[4], tx[4];
    int n;

    memset(&b, 0, sizeof b);
    add_socket_msg(&b, 42, 1111, 2222, 136);
    n = netproc_parse_diag(b.buf, b.len, ino, rx, tx, 4);
    check(n == 1, "parse: one full message");
    check(ino[0] == 42 && rx[0] == 1111 && tx[0] == 2222,
          "parse: inode and both counters");

    memset(&b, 0, sizeof b);
    add_socket_msg(&b, 1, 10, 20, 136);
    add_socket_msg(&b, 2, 30, 40, 136);
    n = netproc_parse_diag(b.buf, b.len, ino, rx, tx, 4);
    check(n == 2 && ino[1] == 2 && rx[1] == 30 && tx[1] == 40,
          "parse: two messages");

    memset(&b, 0, sizeof b);
    add_socket_msg(&b, 3, 7, 9, offsetof(struct tcp_info, tcpi_bytes_received));
    n = netproc_parse_diag(b.buf, b.len, ino, rx, tx, 4);
    check(n == 1 && tx[0] == 9 && rx[0] == ULLONG_MAX,
          "parse: short tcp_info keeps tx, rx unknown");

    memset(&b, 0, sizeof b);
    add_socket_msg(&b, 3, 7, 9, 100);
    n = netproc_parse_diag(b.buf, b.len, ino, rx, tx, 4);
    check(n == 1 && rx[0] == ULLONG_MAX && tx[0] == ULLONG_MAX,
          "parse: very short tcp_info is unknown, not malformed");

    memset(&b, 0, sizeof b);
    add_socket_msg(&b, 4, 1, 2, 0);
    n = netproc_parse_diag(b.buf, b.len, ino, rx, tx, 4);
    check(n == 1 && rx[0] == ULLONG_MAX && tx[0] == ULLONG_MAX,
          "parse: missing INET_DIAG_INFO is unknown");

    memset(&b, 0, sizeof b);
    add_socket_msg(&b, 5, 1, 2, 136);
    add_done(&b);
    n = netproc_parse_diag(b.buf, b.len, ino, rx, tx, 4);
    check(n == 1, "parse: NLMSG_DONE stops the stream");

    memset(&b, 0, sizeof b);
    add_done(&b);
    n = netproc_parse_diag(b.buf, b.len, ino, rx, tx, 4);
    check(n == 0, "parse: empty dump with NLMSG_DONE");

    memset(&b, 0, sizeof b);
    add_error(&b, -EACCES);
    n = netproc_parse_diag(b.buf, b.len, ino, rx, tx, 4);
    check(n == -1, "parse: NLMSG_ERROR is an error");

    memset(&b, 0, sizeof b);
    add_socket_msg(&b, 6, 1, 2, 136);
    n = netproc_parse_diag(b.buf, b.len - 1, ino, rx, tx, 4);
    check(n == -1, "parse: message longer than the buffer");

    n = netproc_parse_diag(b.buf, 8, ino, rx, tx, 4);
    check(n == -1, "parse: truncated header");

    memset(&b, 0, sizeof b);
    add_socket_msg(&b, 7, 1, 2, 136);
    {
        unsigned short *rta = (unsigned short *)(void *)
            (b.buf + NLMSG_LENGTH(sizeof(struct inet_diag_msg)));

        rta[0] = 0xffff;        /* longer than the rest of the message */
    }
    n = netproc_parse_diag(b.buf, b.len, ino, rx, tx, 4);
    check(n == -1, "parse: truncated attribute");

    memset(&b, 0, sizeof b);
    add_socket_msg(&b, 8, 1, 2, 136);
    add_socket_msg(&b, 9, 3, 4, 136);
    n = netproc_parse_diag(b.buf, b.len, ino, rx, tx, 1);
    check(n == 1 && ino[0] == 8, "parse: max stops after the first triple");

    memset(&b, 0, sizeof b);
    add_socket_msg(&b, 0, 1, 2, 136);
    n = netproc_parse_diag(b.buf, b.len, ino, rx, tx, 4);
    check(n == 0, "parse: inode 0 is not a socket");

    check(netproc_parse_diag(NULL, 0, ino, rx, tx, 4) == 0,
          "parse: empty buffer");
}

static void delta_cases(void)
{
    proc_t p[3];
    unsigned long ino[2] = { 10, 20 };
    unsigned long long rx[2], tx[2];
    int pids[2] = { 100, 200 };

    memset(p, 0, sizeof p);
    p[0].pid = p[0].tgid = 100;
    p[1].pid = p[1].tgid = 200;
    p[2].pid = 101;             /* thread of 100 */
    p[2].tgid = 100;

    netproc_test_reset();

    rx[0] = 1000; tx[0] = 2000;
    rx[1] = 500;  tx[1] = 600;
    check(netproc_test_frame(p, 3, ino, rx, tx, pids, 2, 1.0) == 0,
          "delta: first frame");
    check(p[0].net_rx == 0.0 && p[0].net_tx == 0.0 && p[1].net_rx == 0.0,
          "delta: first sample only sets the baseline");
    check(p[2].net_rx == -1.0 && p[2].net_tx == -1.0,
          "delta: thread rows stay unknown");

    rx[0] = 1500; tx[0] = 2600;
    rx[1] = 500;  tx[1] = 600;
    check(netproc_test_frame(p, 3, ino, rx, tx, pids, 2, 2.0) == 0,
          "delta: second frame");
    check(p[0].net_rx == 500.0 && p[0].net_tx == 600.0,
          "delta: bytes/s from the elapsed second");
    check(p[1].net_rx == 0.0 && p[1].net_tx == 0.0,
          "delta: idle socket is zero, not unknown");

    rx[0] = 1400; tx[0] = 2700;
    check(netproc_test_frame(p, 3, ino, rx, tx, pids, 2, 3.0) == 0,
          "delta: counter reset frame");
    check(p[0].net_rx == 0.0 && p[0].net_tx == 100.0,
          "delta: a counter that goes backwards resets the baseline");

    rx[0] = ULLONG_MAX; tx[0] = 2800;
    check(netproc_test_frame(p, 3, ino, rx, tx, pids, 2, 4.0) == 0,
          "delta: unknown rx frame");
    check(p[0].net_rx == -1.0 && p[0].net_tx == 100.0,
          "delta: unknown direction is -1, the other keeps its rate");

    rx[0] = 500; tx[0] = 600;
    check(netproc_test_frame(p, 3, ino + 1, rx + 1, tx + 1, pids + 1, 1,
                             5.0) == 0,
          "delta: closed socket frame");
    check(p[0].net_rx == 0.0 && p[0].net_tx == 0.0,
          "delta: a process without sockets is zero");

    netproc_test_reset();
}

static int tcp_pair_family(int family, int *srv_out, int *cli_out,
                           int *acc_out)
{
    struct sockaddr_storage ss;
    socklen_t alen = sizeof ss;
    socklen_t slen;
    int srv, cli, acc, one = 1, sz = 1 << 20;

    memset(&ss, 0, sizeof ss);
    if (family == AF_INET6) {
        struct sockaddr_in6 *a = (struct sockaddr_in6 *)(void *)&ss;

        a->sin6_family = AF_INET6;
        a->sin6_addr = in6addr_loopback;
        a->sin6_port = 0;
        slen = sizeof *a;
    } else {
        struct sockaddr_in *a = (struct sockaddr_in *)(void *)&ss;

        a->sin_family = AF_INET;
        a->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        a->sin_port = 0;
        slen = sizeof *a;
    }
    srv = socket(family, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (srv < 0)
        return -1;
    (void)setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    (void)setsockopt(srv, SOL_SOCKET, SO_RCVBUF, &sz, sizeof sz);
    if (bind(srv, (struct sockaddr *)&ss, slen) != 0 ||
        listen(srv, 1) != 0 ||
        getsockname(srv, (struct sockaddr *)&ss, &alen) != 0) {
        close(srv);
        return -1;
    }
    cli = socket(family, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (cli < 0) {
        close(srv);
        return -1;
    }
    (void)setsockopt(cli, SOL_SOCKET, SO_SNDBUF, &sz, sizeof sz);
    if (connect(cli, (struct sockaddr *)&ss, alen) != 0) {
        close(cli);
        close(srv);
        return -1;
    }
    acc = accept(srv, NULL, NULL);
    if (acc < 0) {
        close(cli);
        close(srv);
        return -1;
    }
    *srv_out = srv;
    *cli_out = cli;
    *acc_out = acc;
    return 0;
}

static int tcp_pair(int *srv_out, int *cli_out, int *acc_out)
{
    return tcp_pair_family(AF_INET, srv_out, cli_out, acc_out);
}

static int push_bytes(int cli, int acc, size_t want)
{
    static char buf[65536];
    size_t got = 0;

    memset(buf, 'n', want < sizeof buf ? want : sizeof buf);
    if (write(cli, buf, want) != (ssize_t)want)
        return -1;
    while (got < want) {
        ssize_t r = read(acc, buf, want - got < sizeof buf ? want - got
                                                        : sizeof buf);

        if (r < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (r == 0)
            return -1;
        got += (size_t)r;
    }
    return 0;
}

/*
 * End-to-end check with a real loopback connection: the first frame reads
 * the fd table and /proc/net/tcp (baseline 0), later frames use the exact
 * per-socket queries, and a connection opened after a walk is found by the
 * next walk and gets its own baseline. Skipped where netlink or the byte
 * counters are not available (containers with seccomp, very old kernels).
 */
static void loopback_case(void)
{
    int srv = -1, cli = -1, acc = -1;
    proc_t p[2];

    proc_root_set("/proc");
    netproc_test_reset();
    if (!proc_root_is_procfs()) {
        check(1, "tcp: skipped (not a procfs root)");
        return;
    }
    memset(p, 0, sizeof p);
    p[0].pid = p[0].tgid = getpid();
    p[1].pid = p[1].tgid = getppid();
    if (tcp_pair(&srv, &cli, &acc) != 0) {
        check(0, "tcp: loopback pair");
        netproc_test_reset();
        return;
    }
    netproc_update(p, 2, 100.0);
    if (strcmp(netproc_status(), "") != 0 || p[0].net_rx < 0.0 ||
        p[0].net_tx < 0.0) {
        check(1, "tcp: skipped (netlink or tcp_info unavailable)");
        goto out;
    }
    check(p[0].net_rx == 0.0 && p[0].net_tx == 0.0,
          "tcp: first frame only sets the baseline");

    if (push_bytes(cli, acc, 65536) != 0) {
        check(0, "tcp: loopback transfer");
        goto out;
    }
    netproc_update(p, 2, 101.0);
    check(p[0].net_rx >= 60000.0 && p[0].net_tx >= 60000.0,
          "tcp: exact sampling follows loopback traffic");

    if (push_bytes(cli, acc, 32768) != 0) {
        check(0, "tcp: second loopback transfer");
        goto out;
    }
    netproc_update(p, 2, 102.5);
    check(p[0].net_rx >= 20000.0 && p[0].net_tx >= 20000.0,
          "tcp: exact sampling uses the real elapsed time");

    close(cli);
    close(acc);
    close(srv);
    cli = acc = srv = -1;
    if (tcp_pair(&srv, &cli, &acc) != 0) {
        check(0, "tcp: second loopback pair");
        goto out;
    }
    /*
     * The last walk was at 102.5, so 104.0 still reuses the map (the old
     * sockets' exact lookups fail, as they should); 106.0 forces a walk,
     * which is where a connection opened after the previous walk appears.
     */
    netproc_update(p, 2, 104.0);
    check(p[0].net_rx == 0.0 && p[0].net_tx == 0.0,
          "tcp: no walk means an unknown connection stays at 0");
    netproc_update(p, 2, 106.0);
    check(p[0].net_rx == 0.0 && p[0].net_tx == 0.0,
          "tcp: a connection found by the walk starts at 0");
    if (push_bytes(cli, acc, 65536) != 0) {
        check(0, "tcp: third loopback transfer");
        goto out;
    }
    netproc_update(p, 2, 107.0);
    check(p[0].net_rx >= 60000.0 && p[0].net_tx >= 60000.0,
          "tcp: new connection sampled after the walk");

out:
    if (cli >= 0)
        close(cli);
    if (acc >= 0)
        close(acc);
    if (srv >= 0)
        close(srv);
    netproc_test_reset();
}

/* Same end-to-end check over ::1, which exercises the tcp6 id parser. */
static void loopback_v6_case(void)
{
    int srv = -1, cli = -1, acc = -1;
    proc_t p[2];

    proc_root_set("/proc");
    netproc_test_reset();
    if (!proc_root_is_procfs() ||
        tcp_pair_family(AF_INET6, &srv, &cli, &acc) != 0) {
        check(1, "tcp6: skipped (IPv6 unavailable)");
        if (srv >= 0)
            close(srv);
        if (cli >= 0)
            close(cli);
        if (acc >= 0)
            close(acc);
        return;
    }
    memset(p, 0, sizeof p);
    p[0].pid = p[0].tgid = getpid();
    p[1].pid = p[1].tgid = getppid();
    netproc_update(p, 2, 200.0);
    if (strcmp(netproc_status(), "") != 0 || p[0].net_rx < 0.0) {
        check(1, "tcp6: skipped (netlink or tcp_info unavailable)");
        goto out;
    }
    if (push_bytes(cli, acc, 65536) != 0) {
        check(0, "tcp6: loopback transfer");
        goto out;
    }
    netproc_update(p, 2, 201.0);
    check(p[0].net_rx >= 60000.0 && p[0].net_tx >= 60000.0,
          "tcp6: exact sampling follows loopback traffic");

out:
    close(cli);
    close(acc);
    close(srv);
    netproc_test_reset();
}

static void fixture_root_case(void)
{
    char root[] = "/tmp/mtop-netproc-XXXXXX";
    proc_t p[2];

    if (!mkdtemp(root)) {
        perror("mkdtemp");
        failures++;
        return;
    }
    memset(p, 0, sizeof p);
    p[0].pid = p[0].tgid = 1;
    p[1].pid = p[1].tgid = 2;
    proc_root_set(root);
    netproc_update(p, 2, 10.0);
    check(strcmp(netproc_status(), "fixture root") == 0,
          "update: a fixture root is reported");
    check(p[0].net_rx == -1.0 && p[1].net_tx == -1.0,
          "update: fixture root leaves every value unknown");
    rmdir(root);
    netproc_test_reset();
}

int main(void)
{
    parse_cases();
    delta_cases();
    loopback_case();
    loopback_v6_case();
    fixture_root_case();
    netproc_free();
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
