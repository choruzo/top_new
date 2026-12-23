/*
 * test_container.c - container name sources: Docker and Podman JSON parsing
 * (escapes, nested keys, truncation at every byte, invalid names/ids),
 * HTTP response decoding (plain and chunked), cgroup container detection,
 * the Podman file cache with prefix matching, the synthetic proc-root
 * guard, and the Docker socket client against a temporary AF_UNIX server
 * (including a server that never answers within the 150 ms deadline).
 */
#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include "container.h"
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

static const char *id64 =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

static int write_text(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");

    if (!f)
        return -1;
    if (fputs(text, f) == EOF) {
        fclose(f);
        return -1;
    }
    return fclose(f) == 0 ? 0 : -1;
}

static void mkdir_p(const char *path)
{
    char b[512];
    size_t i, n = strlen(path);

    if (n >= sizeof b)
        return;
    memcpy(b, path, n + 1);
    for (i = 1; i < n; i++) {
        if (b[i] == '/') {
            b[i] = 0;
            mkdir(b, 0700);
            b[i] = '/';
        }
    }
    mkdir(b, 0700);
}

static int make_podman_file(const char *home, const char *json)
{
    char dir[512], path[600];

    snprintf(dir, sizeof dir, "%s/.local/share/containers/storage/"
             "overlay-containers", home);
    mkdir_p(dir);
    snprintf(path, sizeof path, "%s/containers.json", dir);
    return write_text(path, json);
}

static void test_docker_json(void)
{
    char buf[4096];
    container_entry_t out[8];
    const char *j;
    int n;

    snprintf(buf, sizeof buf,
             "["
             "{\"Id\":\"%s\",\"Names\":[\"/web-1\",\"/alias\"],"
             "\"Labels\":{\"Id\":\"ffffffffffffffffffffffffffffffffffffffff"
             "ffffffffffffffffffffffffffff\",\"Names\":[\"/nested\"]}},"
             "{\"Labels\":{\"Id\":\"eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee"
             "eeeeeeeeeeeeeeeeeeeeeeeeeeeeee\",\"Names\":[\"/nested2\"]},"
             "\"Names\":[\"/db\"],"
             "\"Id\":\"FEDCBA9876543210FEDCBA9876543210FEDCBA9876543210"
             "FEDCBA9876543210\"}"
             "]",
             id64);
    j = buf;
    n = container_parse_docker(j, strlen(j), out, 8);
    check(n == 2, "docker: two top-level containers parsed");
    check(n == 2 && strcmp(out[0].id, id64) == 0 &&
          strcmp(out[0].name, "web-1") == 0,
          "docker: Id and first Names entry, leading slash stripped");
    check(n == 2 && !strcmp(out[1].name, "db") &&
          !strncmp(out[1].id, "fedcba", 6),
          "docker: nested Labels keys ignored, hex id lowercased");

    /* Escapes: decoded dash/underscore and escaped quote in ignored fields. */
    snprintf(buf, sizeof buf,
             "[{\"Id\":\"%s\","
             "\"Names\":[\"a\\u002db\\u005fc\"],"
             "\"Labels\":{\"x\":\"q\\\"r\\\\s\\/t\",\"a\":[1,true,false,null,"
             "-2.5e+3]}}]",
             id64);
    n = container_parse_docker(buf, strlen(buf), out, 8);
    check(n == 1 && !strcmp(out[0].name, "a-b_c"),
          "docker: JSON escapes and \\u sequences decoded in names");
    check(n == 1 && !strcmp(out[0].id, id64),
          "docker: nested arrays/numbers/escapes skipped cleanly");

    /* Leading slash given as a \u escape is still stripped. */
    snprintf(buf, sizeof buf,
             "[{\"Id\":\"%s\",\"Names\":[\"\\u002fweb-2\"]}]", id64);
    n = container_parse_docker(buf, strlen(buf), out, 8);
    check(n == 1 && !strcmp(out[0].name, "web-2"),
          "docker: escaped leading slash stripped");
}

static void test_podman_json(void)
{
    char buf[4096];
    container_entry_t out[8];
    int n;

    snprintf(buf, sizeof buf,
             "["
             "{\"id\":\"1111111111111111111111111111111111111111111111111111"
             "111111111111\",\"names\":[\"api\"],"
             "\"mounts\":{\"id\":\"2222222222222222222222222222222222222222"
             "2222222222222222222222222222\",\"names\":[\"bad\"]}},"
             "{\"id\":\"%s\",\"names\":[\"db\"]}"
             "]",
             id64);
    n = container_parse_podman(buf, strlen(buf), out, 8);
    check(n == 2, "podman: two top-level containers parsed");
    check(n == 2 && !strcmp(out[0].name, "api") &&
          !strncmp(out[0].id, "111111111111", 12),
          "podman: lowercase id/names keys, nested keys ignored");
    check(n == 2 && !strcmp(out[1].name, "db") && !strcmp(out[1].id, id64),
          "podman: second container");

    n = container_parse_podman(buf, strlen(buf), out, 1);
    check(n == 1, "podman: output cap keeps at most max entries");

    n = container_parse_docker("[]", 2, out, 8);
    check(n == 0, "json: empty array has no entries");
}

static void test_invalid(void)
{
    char buf[4096], name64[80];
    container_entry_t out[8];
    int n;

    /* Too-short, 65-char and non-hex ids are ignored. */
    {
        char id65[CONTAINER_ID_MAX + 2];

        snprintf(id65, sizeof id65, "%sa", id64);
        snprintf(buf, sizeof buf,
                 "[{\"Id\":\"0123456789a\",\"Names\":[\"/short\"]},"
                 "{\"Id\":\"%s\",\"Names\":[\"/long-65\"]},"
                 "{\"Id\":\"0123456789abx4\",\"Names\":[\"/nonhex\"]},"
                 "{\"Id\":\"%s\",\"Names\":[\"good_name.-0\"]}]",
                 id65, id64);
    }
    n = container_parse_docker(buf, strlen(buf), out, 8);
    check(n == 1 && !strcmp(out[0].name, "good_name.-0"),
          "ids: too-short, 65-char and non-hex ids rejected");

    /* Invalid names: spaces, slashes, symbols, empty, over 63 chars. */
    memset(name64, 'a', 64);
    name64[64] = 0;
    snprintf(buf, sizeof buf,
             "[{\"Id\":\"%s\",\"Names\":[\"/bad name\"]},"
             "{\"Id\":\"%s\",\"Names\":[\"/bad/name\"]},"
             "{\"Id\":\"%s\",\"Names\":[\"/bad@name\"]},"
             "{\"Id\":\"%s\",\"Names\":[\"/\"]},"
             "{\"Id\":\"%s\",\"Names\":[\"/%s\"]},"
             "{\"Id\":\"%s\",\"Names\":[\"/ok\"]}]",
             id64, id64, id64, id64, id64, name64, id64);
    n = container_parse_docker(buf, strlen(buf), out, 8);
    check(n == 1 && !strcmp(out[0].name, "ok"),
          "names: untrusted characters and >63 chars rejected");

    memset(name64, 'b', 63);
    name64[63] = 0;
    snprintf(buf, sizeof buf,
             "[{\"Id\":\"%s\",\"Names\":[\"/%s\"]}]", id64, name64);
    n = container_parse_docker(buf, strlen(buf), out, 8);
    check(n == 1 && !strcmp(out[0].name, name64),
          "names: exactly 63 characters accepted");

    snprintf(buf, sizeof buf,
             "[{\"Id\":\"%s\",\"Names\":[]},"
             "{\"Id\":\"%s\",\"Names\":\"not-an-array\"}]", id64, id64);
    n = container_parse_podman(buf, strlen(buf), out, 8);
    check(n == 0, "names: empty or non-array Names ignored");
}

static void test_truncated_hostile(void)
{
    char sample[1024], deep[4096];
    container_entry_t out[8];
    size_t len, i;
    int ok;

    snprintf(sample, sizeof sample,
             "[{\"Id\":\"%s\",\"Names\":[\"/ok\"],"
             "\"x\":{\"a\":[1,true,null,\"s\\\"q\"]}}]", id64);
    len = strlen(sample);
    ok = 1;
    for (i = 0; i < len; i++) {
        char *cut = malloc(i ? i : 1);
        int r;

        if (!cut)
            abort();
        memcpy(cut, sample, i);
        r = container_parse_docker(cut, i, out, 8);
        if (r != -1)
            ok = 0;
        free(cut);
    }
    check(ok, "truncated: docker rejected at every byte");
    {
        char pod[1024];
        size_t plen;

        memcpy(pod, sample, len + 1);
        memcpy(strstr(pod, "\"Id\""), "\"id\"", 4);
        memcpy(strstr(pod, "\"Names\""), "\"names\"", 7);
        plen = strlen(pod);
        ok = 1;
        for (i = 0; i < plen; i++) {
            char *cut = malloc(i ? i : 1);
            int r;

            if (!cut)
                abort();
            memcpy(cut, pod, i);
            r = container_parse_podman(cut, i, out, 8);
            if (r != -1)
                ok = 0;
            free(cut);
        }
    }
    check(ok, "truncated: podman rejected at every byte");

    check(container_parse_docker("[", 1, out, 8) == -1,
          "hostile: unclosed array rejected");
    check(container_parse_docker("[] trailing", 11, out, 8) == -1,
          "hostile: trailing garbage rejected");
    check(container_parse_docker("[1,2]", 5, out, 8) == 0,
          "hostile: non-object elements skipped");
    check(container_parse_docker("[{\"Id\":\"%s\",\"Names\":[\"/x\"", 40,
                                 out, 8) == -1,
          "hostile: unterminated string rejected");
    snprintf(deep, sizeof deep,
             "[{\"Id\":\"%s\",\"Names\":[\"/ok\"],\"deep\":", id64);
    len = strlen(deep);
    for (i = 0; i < 100; i++)
        deep[len++] = '[';
    for (i = 0; i < 100; i++)
        deep[len++] = ']';
    deep[len++] = '}';
    deep[len++] = ']';
    deep[len] = 0;
    check(container_parse_docker(deep, len, out, 8) == -1,
          "hostile: nesting deeper than the limit rejected");

    snprintf(sample, sizeof sample,
             "[{\"Id\":\"%s\",\"Names\":[\"a\\q\"]}]", id64);
    check(container_parse_docker(sample, strlen(sample), out, 8) == -1,
          "hostile: invalid escape rejected");
    snprintf(sample, sizeof sample,
             "[{\"Id\":\"%s\",\"Names\":[\"a\nb\"]}]", id64);
    check(container_parse_docker(sample, strlen(sample), out, 8) == -1,
          "hostile: raw control character rejected");
    snprintf(sample, sizeof sample,
             "[{\"Id\":\"%s\",\"Names\":[\"\\ud83d\\ude00\"]}]", id64);
    check(container_parse_docker(sample, strlen(sample), out, 8) == 0,
          "hostile: valid surrogate escape decodes to non-name (skipped)");
    snprintf(sample, sizeof sample,
             "[{\"Id\":\"%s\",\"Names\":[\"\\ud83d\"]}]", id64);
    check(container_parse_docker(sample, strlen(sample), out, 8) == -1,
          "hostile: unpaired surrogate escape rejected");
}

static void test_http(void)
{
    char resp[2048], body[2048], chunk[2048];
    container_entry_t out[8];
    long n;
    size_t jsonlen, half, len, i;
    int ok;

    snprintf(resp, sizeof resp,
             "HTTP/1.1 200 OK\r\n"
             "Content-Type: application/json\r\n"
             "Content-Length: 999\r\n"
             "\r\n"
             "[{\"Id\":\"%s\",\"Names\":[\"/plain\"]}]", id64);
    n = container_http_body(resp, strlen(resp), body, sizeof body);
    check(n > 0 && !strncmp(body, "[{\"Id\"", 6),
          "http: headers stripped from a plain HTTP response");
    check(n > 0 && container_parse_docker(body, (size_t)n, out, 8) == 1 &&
          !strcmp(out[0].name, "plain"),
          "http: response body parsed as Docker JSON");

    snprintf(chunk, sizeof chunk, "[{\"Id\":\"%s\",\"Names\":[\"/chunk\"]}]",
             id64);
    jsonlen = strlen(chunk);
    half = jsonlen / 2;
    snprintf(resp, sizeof resp,
             "HTTP/1.1 200 OK\r\n"
             "Transfer-Encoding: chunked\r\n"
             "\r\n"
             "%zx\r\n%.*s\r\n"
             "%zx\r\n%s\r\n"
             "0\r\n\r\n",
             half, (int)half, chunk, jsonlen - half, chunk + half);
    len = strlen(resp);
    n = container_http_body(resp, len, body, sizeof body);
    check(n == (long)jsonlen && strcmp(body, chunk) == 0,
          "http: chunked response decoded");
    check(n == (long)jsonlen &&
          container_parse_docker(body, (size_t)n, out, 8) == 1 &&
          !strcmp(out[0].name, "chunk"),
          "http: chunked body parsed as Docker JSON");

    ok = 1;
    for (i = 0; i < len; i++) {
        char *cut = malloc(i ? i : 1);

        if (!cut)
            abort();
        memcpy(cut, resp, i);
        if (container_http_body(cut, i, body, sizeof body) != -1)
            ok = 0;
        free(cut);
    }
    check(ok, "http: truncated chunked response rejected at every byte");

    check(container_http_body("HTTP/1.0 200 OK\r\n", 19, body, sizeof body) == -1,
          "http: response without end of headers rejected");
    check(container_http_body("junk\r\n\r\n[]", 10, body, sizeof body) == -1,
          "http: non-HTTP prefix rejected");
}

static void test_cgroup(void)
{
    const struct {
        const char *text, *kind, *id;
    } cases[] = {
        {"0::/system.slice/docker-0123456789abcdef0123456789abcdef0123456789"
         "abcdef0123456789abcdef.scope\n",
         "docker", id64},
        {"1:cpu:/docker/0123456789abcdef0123456789abcdef0123456789abcdef0123"
         "456789abcdef\n",
         "docker", id64},
        {"0::/system.slice/cri-containerd-0123456789abcdef0123456789abcdef0123"
         "456789abcdef0123456789abcdef.scope\n",
         "containerd", id64},
        {"0::/containerd/0123456789abcdef0123456789abcdef0123456789abcdef0123"
         "456789abcdef\n",
         "containerd", id64},
        {"0::/system.slice/libpod-0123456789abcdef0123456789abcdef0123456789"
         "abcdef0123456789abcdef.scope\n",
         "podman", id64},
        {"1:cpu:/libpod/0123456789abcdef0123456789abcdef0123456789abcdef0123"
         "456789abcdef\n",
         "podman", id64},
        {"1:cpu:/lxc/ubuntu\n", "lxc", "ubuntu"},
        {"0::/lxc.payload.alpine\n", "lxc", "alpine"},
        {"0::/kubepods/besteffort/pod123/0123456789abcdef0123456789abcdef0123"
         "456789abcdef0123456789abcdef\n",
         "k8s", id64},
        {"system.slice/docker-0123456789abcdef0123456789abcdef0123456789",
         "docker", "0123456789abcdef0123456789abcdef0123456789"},
    };
    size_t i;

    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        char kind[CONTAINER_KIND_MAX], id[CONTAINER_ID_MAX + 1];
        int r = container_parse_cgroup(cases[i].text, kind, sizeof kind, id,
                                       sizeof id);

        check(r == 1 && !strcmp(kind, cases[i].kind) &&
              !strcmp(id, cases[i].id),
              "cgroup: container kind and full id extracted");
    }
    {
        char kind[CONTAINER_KIND_MAX], id[CONTAINER_ID_MAX + 1];

        check(container_parse_cgroup("0::/user.slice/session.scope\n", kind,
                                     sizeof kind, id, sizeof id) == 0,
              "cgroup: non-container path not detected");
        check(container_parse_cgroup("1:cpu:/a/b\n2:memory:/long/path/last\n",
                                     kind, sizeof kind, id, sizeof id) == 0,
              "cgroup: generic hierarchies not detected");
        check(!container_parse_cgroup("0::/a/foolxc/b\n", kind, sizeof kind, id, sizeof id) &&
              !container_parse_cgroup("mydocker/b", kind, sizeof kind, id, sizeof id),
              "cgroup: tags only match whole components");
        check(container_parse_cgroup("docker/0123456789ab", kind, sizeof kind, id, sizeof id) &&
              !strcmp(kind, "docker") && !strcmp(id, "0123456789ab"), "cgroup: short form");
    }
}

static int make_listen_socket(const char *path, int *out)
{
    struct sockaddr_un addr;
    int fd;

    unlink(path);
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof addr.sun_path, "%s", path);
    if (bind(fd, (const struct sockaddr *)&addr, sizeof addr) < 0 ||
        listen(fd, 4) < 0) {
        close(fd);
        return -1;
    }
    *out = fd;
    return 0;
}

static void write_all(int fd, const char *s)
{
    size_t len = strlen(s), off = 0;

    while (off < len) {
        ssize_t n = write(fd, s + off, len - off);

        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        off += (size_t)n;
    }
}

/* Fork a server on path. silent != 0 accepts and never answers. */
static pid_t start_server(const char *path, const char *response, int silent)
{
    int lfd;
    pid_t pid;

    if (make_listen_socket(path, &lfd) < 0)
        return -1;
    pid = fork();
    if (pid < 0) {
        close(lfd);
        return -1;
    }
    if (pid == 0) {
        int c = accept(lfd, NULL, NULL);

        if (c < 0)
            _exit(1);
        if (silent) {
            for (;;)
                pause();
        }
        {
            char req[2048];
            size_t used = 0;
            int got_header = 0;

            while (used + 1 < sizeof req) {
                ssize_t n = read(c, req + used, sizeof req - 1 - used);

                if (n < 0 && errno == EINTR)
                    continue;
                if (n <= 0)
                    break;
                used += (size_t)n;
                req[used] = 0;
                if (strstr(req, "\r\n\r\n"))
                    got_header = 1;
                if (got_header)
                    break;
            }
            req[used] = 0;
            {
                const char *want = "GET /containers/json HTTP/1.0\r\n";

                if (!got_header ||
                    strncmp(req, want, strlen(want)) != 0)
                    _exit(2);
            }
            write_all(c, response);
            close(c);
            _exit(0);
        }
    }
    close(lfd);
    return pid;
}

static void test_socket_server(const char *dir, const char *home_empty)
{
    char sock[512], sock2[512], resp[1024];
    char old_home[512];
    int lfd;
    int st = 0;
    pid_t pid;
    int r;
    const char *old = getenv("HOME");

    if (old)
        snprintf(old_home, sizeof old_home, "%s", old);

    snprintf(sock, sizeof sock, "%s/docker.sock", dir);
    snprintf(resp, sizeof resp,
             "HTTP/1.0 200 OK\r\n"
             "Content-Type: application/json\r\n"
             "Connection: close\r\n"
             "\r\n"
             "[{\"Id\":\"%s\",\"Names\":[\"/socket-web\"]}]", id64);
    setenv("HOME", home_empty, 1);
    proc_root_set("/proc");
    container_free();
    container_set_docker_socket(sock);
    pid = start_server(sock, resp, 0);
    check(pid > 0, "socket: temporary AF_UNIX server started");
    if (pid > 0) {
        const char *name = container_name(id64);

        check(!strcmp(name, "socket-web"),
              "socket: Docker GET /containers/json response resolved");
        r = waitpid(pid, &st, 0);
        check(r == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0,
              "socket: server saw only GET /containers/json HTTP/1.0");
        check(!strcmp(container_name("0123456789ab"), "socket-web"),
              "socket: 12-char prefix matches the cached id");
        check(!strcmp(container_name("0123456789"), ""),
              "socket: 10-char id is too short");
        check(!strcmp(container_name("0123456789zz"), ""),
              "socket: non-hex id is unknown");
        check(!strcmp(container_name("ffffffffffff"), ""),
              "socket: unknown id returns empty");
    }
    unlink(sock);

    /* Server accepts but never answers: the call must return in ~150 ms. */
    snprintf(sock2, sizeof sock2, "%s/silent.sock", dir);
    container_free();
    container_set_docker_socket(sock2);
    pid = start_server(sock2, "", 1);
    if (pid > 0) {
        double t0 = mono(), elapsed;
        const char *name = container_name(id64);

        elapsed = mono() - t0;
        check(!strcmp(name, ""), "socket: silent server yields unknown");
        check(elapsed >= 0.10 && elapsed < 0.50,
              "socket: silent server returns within the 150 ms deadline");
        kill(pid, SIGKILL);
        waitpid(pid, &st, 0);
    }
    unlink(sock2);

    /* No connection is attempted for a synthetic proc root. */
    snprintf(sock, sizeof sock, "%s/guard.sock", dir);
    if (make_listen_socket(sock, &lfd) == 0) {
        struct pollfd pfd;
        const char *name;
        char home_guard[512];
        char json[512];

        snprintf(home_guard, sizeof home_guard, "%s/guardhome", dir);
        mkdir(home_guard, 0700);
        snprintf(json, sizeof json,
                 "[{\"id\":\"%s\",\"names\":[\"leak\"]}]", id64);
        make_podman_file(home_guard, json);
        setenv("HOME", home_guard, 1);
        proc_root_set(dir);
        container_set_docker_socket(sock);
        container_free();
        name = container_name(id64);
        check(!strcmp(name, ""), "proc-root: another root yields unknown");
        pfd.fd = lfd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        check(poll(&pfd, 1, 0) == 0,
              "proc-root: socket not touched from a synthetic root");
        proc_root_set("/proc");
        close(lfd);
        unlink(sock);
    }

    container_set_docker_socket(NULL);
    if (old)
        setenv("HOME", old, 1);
    container_free();
}

static double fake_now;
static double fake_clock(void) { return fake_now; }

static void test_podman_file(const char *dir)
{
    char home[512], json[1024], sock[512], idb[80];
    int r;

    snprintf(home, sizeof home, "%s/home", dir);
    mkdir(home, 0700);
    memset(idb, 'b', CONTAINER_ID_MAX);
    idb[CONTAINER_ID_MAX] = 0;
    snprintf(json, sizeof json,
             "["
             "{\"id\":\"%s\",\"names\":[\"file-db\"]},"
             "{\"id\":\"%s\",\"names\":[\"bad name\"]}"
             "]",
             id64, idb);
    r = make_podman_file(home, json);
    check(r == 0, "podman file: fixture written");
    snprintf(sock, sizeof sock, "%s/none.sock", dir);
    setenv("HOME", home, 1);
    proc_root_set("/proc");
    container_set_docker_socket(sock);
    container_free();

    check(!strcmp(container_name(id64), "file-db"),
          "podman file: full id resolved");
    check(!strcmp(container_name("0123456789ab"), "file-db"),
          "podman file: 12-char prefix resolved");
    check(!strcmp(container_name("0123456789ABC"), "file-db"),
          "podman file: uppercase prefix resolved");
    check(!strcmp(container_name("bbbbbbbbbbbb"), ""),
          "podman file: invalid name in file treated as unknown");
    check(!strcmp(container_name("0123456789a"), ""),
          "podman file: too-short query returns empty");
    check(!strcmp(container_name("cccccccccccc"), ""),
          "podman file: unknown id gives no name");

    /* a container that starts right after a load gets its name later */
    container_set_clock(fake_clock);
    container_free();
    fake_now = 100;
    container_name("cccccccccccc");             /* loads at 100 */
    snprintf(json, sizeof json, "[{\"id\":\"%s\",\"names\":[\"late\"]},"
             "{\"id\":\"cccccccccccc\",\"names\":[\"later\"]}]", idb);
    check(make_podman_file(home, json) == 0, "podman file: rewritten");
    fake_now = 105;
    check(!strcmp(container_name("bbbbbbbbbbbb"), ""), "too soon to load again");
    fake_now = 111;
    check(!strcmp(container_name("bbbbbbbbbbbb"), "late"), "asked again after the period");
    check(!strcmp(container_name("cccccccccccc"), "later"), "negative result recovers");
    /* unknown ids are asked for less and less often, but never forgotten */
    container_free();
    fake_now = 200;
    container_name("dddddddddddd");
    fake_now = 210;
    container_name("dddddddddddd");             /* still unknown: wait 20 s */
    check(make_podman_file(home, "[{\"id\":\"dddddddddddd\",\"names\":[\"slow\"]}]") == 0,
          "podman file: rewritten again");
    fake_now = 225;
    check(!strcmp(container_name("dddddddddddd"), ""), "backoff");
    fake_now = 231;
    check(!strcmp(container_name("dddddddddddd"), "slow"), "backoff ends");
    container_set_clock(NULL);
    container_set_docker_socket(NULL);
    container_free();
}

int main(void)
{
    char dir[] = "/tmp/mtop-container-XXXXXX";
    char home_empty[512];
    char old_home[512];
    const char *old = getenv("HOME");

    if (old)
        snprintf(old_home, sizeof old_home, "%s", old);
    if (!mkdtemp(dir)) {
        perror("mkdtemp");
        return 1;
    }
    snprintf(home_empty, sizeof home_empty, "%s/empty", dir);
    mkdir(home_empty, 0700);
    proc_root_set("/proc");
    setenv("HOME", home_empty, 1);
    container_set_docker_socket(NULL);
    container_free();

    test_docker_json();
    test_podman_json();
    test_invalid();
    test_truncated_hostile();
    test_http();
    test_cgroup();
    test_podman_file(dir);
    test_socket_server(dir, home_empty);

    if (old_home[0])
        setenv("HOME", old_home, 1);
    else
        unsetenv("HOME");
    proc_root_set("/proc");
    container_free();

    printf("%d checks, %d failures\n", checks, failures);
    if (failures)
        return 1;
    puts("container names: ok");
    return 0;
}
