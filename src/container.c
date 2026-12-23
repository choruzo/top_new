/*
 * container.c - container names for the cgroups panel and the process
 * detail, read only from Docker (/var/run/docker.sock, GET /containers/json)
 * and Podman (containers.json). Sources are optional: any failure means
 * "unknown" and nothing is reported to the UI.
 *
 * A fixed cache holds at most 256 results, positive and negative, with LRU
 * eviction. An unknown id triggers a source reload at most once every ten
 * seconds. With a synthetic proc root (--proc-root / MTOP_PROC_ROOT) no
 * socket or host file is touched at all.
 */
#define _GNU_SOURCE

#include "container.h"
#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#define CACHE_MAX 256
#define RELOAD_PERIOD 10.0
#define RETRY_MAX 300.0
#define DOCKER_SOCKET "/var/run/docker.sock"
#define DOCKER_TIMEOUT 0.150
#define DOCKER_RESPONSE_MAX (1024u * 1024u)
#define PODMAN_FILE_MAX (4u * 1024u * 1024u)
#define JSON_MAX_DEPTH 64
#define SOCK_PATH_MAX 128

/* ------------------------------------------------------------------ */
/* cache                                                               */
/* ------------------------------------------------------------------ */

typedef struct {
    char key[CONTAINER_ID_MAX + 1];      /* full id, or the queried id      */
    char name[CONTAINER_NAME_MAX + 1];   /* "" = negative result            */
    unsigned stamp;                      /* LRU clock                       */
    double retry, wait;                  /* negative: when to ask again     */
} cache_ent_t;

static cache_ent_t g_cache[CACHE_MAX];
static unsigned g_clock;
static double (*g_now)(void) = mono;
static double g_loaded;
static int g_have_loaded;
static char g_docker_socket[SOCK_PATH_MAX] = DOCKER_SOCKET;

void container_set_docker_socket(const char *path)
{
    if (!path || !*path)
        snprintf(g_docker_socket, sizeof g_docker_socket, "%s", DOCKER_SOCKET);
    else
        snprintf(g_docker_socket, sizeof g_docker_socket, "%s", path);
}

void container_set_clock(double (*now)(void))
{
    g_now = now ? now : mono;
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static int valid_id(const char *s)
{
    size_t n = 0;

    while (s[n]) {
        if (hex_digit(s[n]) < 0)
            return 0;
        n++;
    }
    return n >= 12 && n <= CONTAINER_ID_MAX;
}

static void lower_id(char *dst, size_t cap, const char *src)
{
    size_t i, n = strlen(src);

    if (n >= cap)
        n = cap - 1;
    for (i = 0; i < n; i++) {
        char c = src[i];

        if (c >= 'A' && c <= 'F')
            c = (char)(c - 'A' + 'a');
        dst[i] = c;
    }
    dst[n] = 0;
}

/* Container names: [A-Za-z0-9_.-], non-empty, at most 63 characters. */
static int valid_name(const char *s)
{
    size_t n = 0;

    while (s[n]) {
        char c = s[n];

        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-'))
            return 0;
        n++;
        if (n > CONTAINER_NAME_MAX)
            return 0;
    }
    return n > 0;
}

static cache_ent_t *cache_put(const char *id, const char *name)
{
    int slot = -1, victim = 0, i;
    unsigned oldest = ~0u;
    size_t n;

    for (i = 0; i < CACHE_MAX; i++) {
        cache_ent_t *e = &g_cache[i];

        if (e->key[0]) {
            if (strcmp(e->key, id) == 0) {
                slot = i;
                break;
            }
            if (e->stamp < oldest) {
                oldest = e->stamp;
                victim = i;
            }
        } else if (slot < 0) {
            slot = i;
        }
    }
    if (slot < 0)
        slot = victim;
    memset(&g_cache[slot], 0, sizeof g_cache[slot]);
    n = strlen(id);
    if (n > CONTAINER_ID_MAX)
        n = CONTAINER_ID_MAX;
    memcpy(g_cache[slot].key, id, n);
    g_cache[slot].key[n] = 0;
    n = strlen(name);
    if (n > CONTAINER_NAME_MAX)
        n = CONTAINER_NAME_MAX;
    memcpy(g_cache[slot].name, name, n);
    g_cache[slot].name[n] = 0;
    g_cache[slot].stamp = ++g_clock;
    return &g_cache[slot];
}

/*
 * Positive exact/prefix matches first, then negative exact matches. Returns
 * the entry (with an empty name for a negative), or NULL.
 */
static cache_ent_t *cache_lookup(const char *id)
{
    size_t len = strlen(id);
    int i;

    for (i = 0; i < CACHE_MAX; i++) {
        cache_ent_t *e = &g_cache[i];

        if (!e->key[0] || !e->name[0])
            continue;
        if (strcmp(e->key, id) == 0) {
            e->stamp = ++g_clock;
            return e;
        }
        if (strlen(e->key) > len && strncmp(e->key, id, len) == 0) {
            e->stamp = ++g_clock;
            return e;
        }
    }
    for (i = 0; i < CACHE_MAX; i++) {
        cache_ent_t *e = &g_cache[i];

        if (e->key[0] && !e->name[0] && strcmp(e->key, id) == 0) {
            e->stamp = ++g_clock;
            return e;
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* minimal bounded JSON scanner                                         */
/* ------------------------------------------------------------------ */

typedef struct {
    const char *buf;
    size_t len;
    size_t pos;
} jscan_t;

static void js_ws(jscan_t *j)
{
    while (j->pos < j->len) {
        char c = j->buf[j->pos];

        if (c != ' ' && c != '\t' && c != '\n' && c != '\r')
            break;
        j->pos++;
    }
}

static void js_put(char *out, size_t cap, size_t *used, int *longer,
                   unsigned char c)
{
    if (!out || cap == 0)
        return;
    if (*used + 1 >= cap) {
        *longer = 1;
        return;
    }
    out[(*used)++] = (char)c;
}

static int js_hex4(jscan_t *j, unsigned *out)
{
    unsigned v = 0;
    int i;

    if (j->pos + 4 > j->len)
        return 0;
    for (i = 0; i < 4; i++) {
        int h = hex_digit(j->buf[j->pos + (size_t)i]);

        if (h < 0)
            return 0;
        v = (v << 4) | (unsigned)h;
    }
    j->pos += 4;
    *out = v;
    return 1;
}

/* Parse a JSON string. out may be NULL to validate and skip it. */
static int js_string(jscan_t *j, char *out, size_t cap, int *longer)
{
    size_t used = 0;
    int over = 0;

    if (longer)
        *longer = 0;
    if (j->pos >= j->len || j->buf[j->pos] != '"')
        return 0;
    j->pos++;
    for (;;) {
        unsigned char c;

        if (j->pos >= j->len)
            return 0;
        c = (unsigned char)j->buf[j->pos++];
        if (c == '"') {
            if (out && cap)
                out[used] = 0;
            if (longer)
                *longer = over;
            return 1;
        }
        if (c < 0x20)
            return 0;
        if (c != '\\') {
            js_put(out, cap, &used, &over, c);
            continue;
        }
        if (j->pos >= j->len)
            return 0;
        c = (unsigned char)j->buf[j->pos++];
        switch (c) {
        case '"': case '\\': case '/':
            js_put(out, cap, &used, &over, c);
            break;
        case 'b':
            js_put(out, cap, &used, &over, '\b');
            break;
        case 'f':
            js_put(out, cap, &used, &over, '\f');
            break;
        case 'n':
            js_put(out, cap, &used, &over, '\n');
            break;
        case 'r':
            js_put(out, cap, &used, &over, '\r');
            break;
        case 't':
            js_put(out, cap, &used, &over, '\t');
            break;
        case 'u': {
            unsigned v, cp;

            if (!js_hex4(j, &v))
                return 0;
            cp = v;
            if (v >= 0xD800u && v <= 0xDBFFu) {
                unsigned lo;

                if (j->pos + 2 > j->len || j->buf[j->pos] != '\\' ||
                    j->buf[j->pos + 1] != 'u')
                    return 0;
                j->pos += 2;
                if (!js_hex4(j, &lo) || lo < 0xDC00u || lo > 0xDFFFu)
                    return 0;
                cp = 0x10000u + ((v - 0xD800u) << 10) + (lo - 0xDC00u);
            } else if (v >= 0xDC00u && v <= 0xDFFFu) {
                return 0;
            }
            if (cp < 0x80u) {
                js_put(out, cap, &used, &over, (unsigned char)cp);
            } else if (cp < 0x800u) {
                js_put(out, cap, &used, &over,
                       0xC0u | (unsigned char)(cp >> 6));
                js_put(out, cap, &used, &over,
                       0x80u | (unsigned char)(cp & 0x3Fu));
            } else if (cp < 0x10000u) {
                js_put(out, cap, &used, &over,
                       0xE0u | (unsigned char)(cp >> 12));
                js_put(out, cap, &used, &over,
                       0x80u | (unsigned char)((cp >> 6) & 0x3Fu));
                js_put(out, cap, &used, &over,
                       0x80u | (unsigned char)(cp & 0x3Fu));
            } else {
                js_put(out, cap, &used, &over,
                       0xF0u | (unsigned char)(cp >> 18));
                js_put(out, cap, &used, &over,
                       0x80u | (unsigned char)((cp >> 12) & 0x3Fu));
                js_put(out, cap, &used, &over,
                       0x80u | (unsigned char)((cp >> 6) & 0x3Fu));
                js_put(out, cap, &used, &over,
                       0x80u | (unsigned char)(cp & 0x3Fu));
            }
            break;
        }
        default:
            return 0;
        }
    }
}

static int js_literal(jscan_t *j, const char *lit)
{
    size_t n = strlen(lit);

    if (j->pos + n > j->len)
        return 0;
    if (memcmp(j->buf + j->pos, lit, n) != 0)
        return 0;
    j->pos += n;
    return 1;
}

static int js_number(jscan_t *j)
{
    size_t p = j->pos;
    const char *b = j->buf;
    size_t n = j->len;

    if (p < n && b[p] == '-')
        p++;
    if (p >= n)
        return 0;
    if (b[p] == '0') {
        p++;
    } else if (b[p] >= '1' && b[p] <= '9') {
        p++;
        while (p < n && b[p] >= '0' && b[p] <= '9')
            p++;
    } else {
        return 0;
    }
    if (p < n && b[p] == '.') {
        p++;
        if (p >= n || b[p] < '0' || b[p] > '9')
            return 0;
        while (p < n && b[p] >= '0' && b[p] <= '9')
            p++;
    }
    if (p < n && (b[p] == 'e' || b[p] == 'E')) {
        p++;
        if (p < n && (b[p] == '+' || b[p] == '-'))
            p++;
        if (p >= n || b[p] < '0' || b[p] > '9')
            return 0;
        while (p < n && b[p] >= '0' && b[p] <= '9')
            p++;
    }
    j->pos = p;
    return 1;
}

static int js_skip(jscan_t *j, int depth);

static int js_skip_object(jscan_t *j, int depth)
{
    if (depth >= JSON_MAX_DEPTH)
        return 0;
    j->pos++;
    js_ws(j);
    if (j->pos < j->len && j->buf[j->pos] == '}') {
        j->pos++;
        return 1;
    }
    for (;;) {
        js_ws(j);
        if (j->pos >= j->len || j->buf[j->pos] != '"')
            return 0;
        if (!js_string(j, NULL, 0, NULL))
            return 0;
        js_ws(j);
        if (j->pos >= j->len || j->buf[j->pos] != ':')
            return 0;
        j->pos++;
        if (!js_skip(j, depth + 1))
            return 0;
        js_ws(j);
        if (j->pos >= j->len)
            return 0;
        if (j->buf[j->pos] == ',') {
            j->pos++;
            continue;
        }
        if (j->buf[j->pos] == '}') {
            j->pos++;
            return 1;
        }
        return 0;
    }
}

static int js_skip_array(jscan_t *j, int depth)
{
    if (depth >= JSON_MAX_DEPTH)
        return 0;
    j->pos++;
    js_ws(j);
    if (j->pos < j->len && j->buf[j->pos] == ']') {
        j->pos++;
        return 1;
    }
    for (;;) {
        if (!js_skip(j, depth + 1))
            return 0;
        js_ws(j);
        if (j->pos >= j->len)
            return 0;
        if (j->buf[j->pos] == ',') {
            j->pos++;
            continue;
        }
        if (j->buf[j->pos] == ']') {
            j->pos++;
            return 1;
        }
        return 0;
    }
}

static int js_skip(jscan_t *j, int depth)
{
    char c;

    if (depth > JSON_MAX_DEPTH)
        return 0;
    js_ws(j);
    if (j->pos >= j->len)
        return 0;
    c = j->buf[j->pos];
    if (c == '"')
        return js_string(j, NULL, 0, NULL);
    if (c == '{')
        return js_skip_object(j, depth);
    if (c == '[')
        return js_skip_array(j, depth);
    if (c == 't')
        return js_literal(j, "true");
    if (c == 'f')
        return js_literal(j, "false");
    if (c == 'n')
        return js_literal(j, "null");
    if (c == '-' || (c >= '0' && c <= '9'))
        return js_number(j);
    return 0;
}

/* Parse a "Names"/"names" array, keeping only the first (canonical) name. */
static int js_names(jscan_t *j, char *name, size_t cap, int *have)
{
    int first = 1;

    *have = 0;
    if (cap)
        name[0] = 0;
    j->pos++;                   /* '[' */
    js_ws(j);
    if (j->pos < j->len && j->buf[j->pos] == ']') {
        j->pos++;
        return 1;
    }
    for (;;) {
        js_ws(j);
        if (j->pos >= j->len)
            return 0;
        if (j->buf[j->pos] == '"') {
            char tmp[256];
            int longer = 0;

            if (!js_string(j, tmp, sizeof tmp, &longer))
                return 0;
            if (first) {
                const char *p = tmp;

                first = 0;
                if (*p == '/')
                    p++;
                if (!longer && valid_name(p) && strlen(p) < cap) {
                    memcpy(name, p, strlen(p) + 1);
                    *have = 1;
                }
            }
        } else if (!js_skip(j, 1)) {
            return 0;
        }
        js_ws(j);
        if (j->pos >= j->len)
            return 0;
        if (j->buf[j->pos] == ',') {
            j->pos++;
            continue;
        }
        if (j->buf[j->pos] == ']') {
            j->pos++;
            return 1;
        }
        return 0;
    }
}

static int js_object_fields(jscan_t *j, int docker, char *id, char *name,
                            int *have_id, int *have_name)
{
    id[0] = 0;
    name[0] = 0;
    *have_id = 0;
    *have_name = 0;
    j->pos++;                   /* '{' */
    js_ws(j);
    if (j->pos < j->len && j->buf[j->pos] == '}') {
        j->pos++;
        return 1;
    }
    for (;;) {
        char key[32];
        int longer = 0, is_id, is_names;

        js_ws(j);
        if (j->pos >= j->len || j->buf[j->pos] != '"')
            return 0;
        if (!js_string(j, key, sizeof key, &longer))
            return 0;
        js_ws(j);
        if (j->pos >= j->len || j->buf[j->pos] != ':')
            return 0;
        j->pos++;
        js_ws(j);
        if (j->pos >= j->len)
            return 0;
        is_id = !longer && !strcmp(key, docker ? "Id" : "id");
        is_names = !longer && !strcmp(key, docker ? "Names" : "names");
        if (is_id) {
            if (j->buf[j->pos] == '"') {
                char tmp[CONTAINER_ID_MAX + 2];
                int tl = 0;

                if (!js_string(j, tmp, sizeof tmp, &tl))
                    return 0;
                if (!tl && valid_id(tmp)) {
                    lower_id(id, CONTAINER_ID_MAX + 1, tmp);
                    *have_id = 1;
                } else {
                    *have_id = 0;
                }
            } else {
                if (!js_skip(j, 1))
                    return 0;
                *have_id = 0;
            }
        } else if (is_names) {
            if (j->buf[j->pos] == '[') {
                if (!js_names(j, name, CONTAINER_NAME_MAX + 1,
                              have_name))
                    return 0;
            } else {
                if (!js_skip(j, 1))
                    return 0;
                *have_name = 0;
            }
        } else if (!js_skip(j, 1)) {
            return 0;
        }
        js_ws(j);
        if (j->pos >= j->len)
            return 0;
        if (j->buf[j->pos] == ',') {
            j->pos++;
            continue;
        }
        if (j->buf[j->pos] == '}') {
            j->pos++;
            return 1;
        }
        return 0;
    }
}

static int js_entries(const char *buf, size_t len, int docker,
                      container_entry_t *out, int max)
{
    jscan_t j;
    int stored = 0;

    if (!buf || max < 0)
        return -1;
    j.buf = buf;
    j.len = len;
    j.pos = 0;
    js_ws(&j);
    if (j.pos >= j.len || buf[j.pos] != '[')
        return -1;
    j.pos++;
    js_ws(&j);
    if (j.pos < j.len && buf[j.pos] == ']') {
        j.pos++;
        js_ws(&j);
        return j.pos == j.len ? 0 : -1;
    }
    for (;;) {
        js_ws(&j);
        if (j.pos >= j.len)
            return -1;
        if (buf[j.pos] == '{') {
            char id[CONTAINER_ID_MAX + 1], name[CONTAINER_NAME_MAX + 1];
            int have_id, have_name;

            if (!js_object_fields(&j, docker, id, name,
                                  &have_id, &have_name))
                return -1;
            if (have_id && have_name && valid_name(name) && stored < max) {
                memcpy(out[stored].id, id, strlen(id) + 1);
                memcpy(out[stored].name, name, strlen(name) + 1);
                stored++;
            }
        } else if (!js_skip(&j, 0)) {
            return -1;
        }
        js_ws(&j);
        if (j.pos >= j.len)
            return -1;
        if (buf[j.pos] == ',') {
            j.pos++;
            continue;
        }
        if (buf[j.pos] == ']') {
            j.pos++;
            break;
        }
        return -1;
    }
    js_ws(&j);
    if (j.pos != j.len)
        return -1;
    return stored;
}

int container_parse_docker(const char *buf, size_t len,
                           container_entry_t *out, int max)
{
    return js_entries(buf, len, 1, out, max);
}

int container_parse_podman(const char *buf, size_t len,
                           container_entry_t *out, int max)
{
    return js_entries(buf, len, 0, out, max);
}

/* ------------------------------------------------------------------ */
/* HTTP response body                                                  */
/* ------------------------------------------------------------------ */

static int ci_equal(const char *a, size_t alen, const char *b)
{
    size_t blen = strlen(b), i;

    if (alen != blen)
        return 0;
    for (i = 0; i < alen; i++) {
        char x = a[i], y = b[i];

        if (x >= 'A' && x <= 'Z')
            x = (char)(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z')
            y = (char)(y - 'A' + 'a');
        if (x != y)
            return 0;
    }
    return 1;
}

static int ci_contains(const char *a, size_t alen, const char *b)
{
    size_t blen = strlen(b), i;

    if (blen == 0 || blen > alen)
        return 0;
    for (i = 0; i + blen <= alen; i++)
        if (ci_equal(a + i, blen, b))
            return 1;
    return 0;
}

long container_http_body(const char *buf, size_t len, char *out, size_t cap)
{
    size_t hdr_end = (size_t)-1, body_start, p, i;
    int chunked = 0;

    if (!buf || !out || cap == 0 || len < 12)
        return -1;
    if (memcmp(buf, "HTTP/", 5) != 0)
        return -1;
    for (i = 0; i + 3 < len; i++) {
        if (buf[i] == '\r' && buf[i + 1] == '\n' &&
            buf[i + 2] == '\r' && buf[i + 3] == '\n') {
            hdr_end = i;
            break;
        }
    }
    if (hdr_end == (size_t)-1)
        return -1;
    body_start = hdr_end + 4;
    p = 0;
    while (p < hdr_end) {
        size_t e = p;

        while (e < hdr_end && !(buf[e] == '\r' && e + 1 < len &&
                                buf[e + 1] == '\n'))
            e++;
        if (e > hdr_end)
            e = hdr_end;
        if (p > 0) {
            const char *colon = memchr(buf + p, ':', e - p);

            if (colon) {
                const char *val;
                size_t nlen = (size_t)(colon - (buf + p));
                size_t vlen;

                while (nlen > 0 && (buf[p + nlen - 1] == ' ' ||
                                    buf[p + nlen - 1] == '\t'))
                    nlen--;
                val = colon + 1;
                vlen = e - (size_t)(val - buf);
                while (vlen > 0 && (*val == ' ' || *val == '\t')) {
                    val++;
                    vlen--;
                }
                if (ci_equal(buf + p, nlen, "Transfer-Encoding") &&
                    ci_contains(val, vlen, "chunked"))
                    chunked = 1;
            }
        }
        if (e >= hdr_end)
            break;
        p = e + 2;
    }
    if (!chunked) {
        size_t avail = len - body_start;
        size_t n = avail < cap - 1 ? avail : cap - 1;

        memcpy(out, buf + body_start, n);
        out[n] = 0;
        return (long)n;
    }
    p = body_start;
    i = 0;                      /* bytes written to out */
    for (;;) {
        size_t sz = 0;
        int digits = 0;

        if (p >= len)
            return -1;
        while (p < len) {
            int h = hex_digit(buf[p]);

            if (h < 0)
                break;
            if (sz > (size_t)-1 / 16 - 1)
                return -1;
            sz = sz * 16 + (size_t)h;
            p++;
            digits++;
        }
        if (!digits || sz > len)
            return -1;
        if (p < len && buf[p] == ';') {
            while (p < len && buf[p] != '\r')
                p++;
        }
        if (p + 1 >= len || buf[p] != '\r' || buf[p + 1] != '\n')
            return -1;
        p += 2;
        if (sz == 0) {
            for (;;) {
                if (p + 1 >= len)
                    return -1;
                if (buf[p] == '\r' && buf[p + 1] == '\n') {
                    p += 2;
                    break;
                }
                while (p + 1 < len &&
                       !(buf[p] == '\r' && buf[p + 1] == '\n'))
                    p++;
                if (p + 1 >= len)
                    return -1;
                p += 2;
            }
            out[i] = 0;
            return (long)i;
        }
        if (p + sz + 2 > len)
            return -1;
        {
            size_t take = sz;

            if (i + take >= cap)
                take = cap - 1 - i;
            if (take > 0) {
                memcpy(out + i, buf + p, take);
                i += take;
            }
            p += sz;
            if (p + 1 >= len || buf[p] != '\r' || buf[p + 1] != '\n')
                return -1;
            p += 2;
        }
        if (i >= cap - 1) {
            out[i] = 0;
            return (long)i;
        }
    }
}

/* ------------------------------------------------------------------ */
/* /proc/<pid>/cgroup container detection                              */
/* ------------------------------------------------------------------ */

int container_parse_cgroup(const char *s, char *kind, size_t kindcap,
                           char *id, size_t idcap)
{
    static const struct {
        const char *tag, *kind;
    } tags[] = {
        {"docker-", "docker"},
        {"/docker/", "docker"},
        {"cri-containerd-", "containerd"},
        {"/containerd/", "containerd"},
        {"libpod-", "podman"},
        {"/libpod/", "podman"},
        {"/lxc/", "lxc"},
        {"/lxc.payload.", "lxc"},
        {"/lxc.payload/", "lxc"},
        {"/kubepods", "k8s"},
    };
    size_t i;

    if (kind && kindcap)
        kind[0] = 0;
    if (id && idcap)
        id[0] = 0;
    if (!s)
        return 0;
    for (i = 0; i < sizeof tags / sizeof tags[0]; i++) {
        /* the short form of a path has lost its first '/' */
        const char *tag = tags[i].tag + (tags[i].tag[0] == '/');
        const char *p = strstr(s, tags[i].tag);
        size_t n, k;

        if (!strncmp(s, tag, strlen(tag)))
            p = s + strlen(tag);
        else if (p)
            p += strlen(tags[i].tag);
        else
            continue;
        if (!strcmp(tags[i].kind, "k8s")) {
            const char *last = strrchr(s, '/');

            p = last ? last + 1 : p;
        }
        n = strcspn(p, "/.\n:");
        k = strlen(tags[i].kind);
        if (kind && kindcap) {
            if (k >= kindcap)
                k = kindcap - 1;
            memcpy(kind, tags[i].kind, k);
            kind[k] = 0;
        }
        if (id && idcap) {
            if (n >= idcap)
                n = idcap - 1;
            memcpy(id, p, n);
            id[n] = 0;
        }
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* sources                                                             */
/* ------------------------------------------------------------------ */

static int wait_fd(int fd, short events, double deadline)
{
    for (;;) {
        double now = mono(), rem;
        int ms, r;
        struct pollfd pfd;

        if (now >= deadline)
            return 0;
        rem = (deadline - now) * 1000.0;
        ms = (int)(rem + 0.5);
        if (ms <= 0)
            return 0;
        pfd.fd = fd;
        pfd.events = events;
        pfd.revents = 0;
        r = poll(&pfd, 1, ms);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            return 0;
        }
        if (r == 0)
            return 0;
        if (pfd.revents & (events | POLLERR | POLLHUP | POLLNVAL))
            return 1;
    }
}

static int docker_fetch(container_entry_t *out, int max)
{
    static const char req[] =
        "GET /containers/json HTTP/1.0\r\n"
        "Host: localhost\r\n"
        "Accept: application/json\r\n"
        "Connection: close\r\n"
        "\r\n";
    char *resp = NULL, *body = NULL;
    int fd = -1, result = 0;
    double deadline;
    size_t sent = 0, total = 0, pathlen;
    struct sockaddr_un addr;

    if (max <= 0)
        return 0;
    resp = malloc(DOCKER_RESPONSE_MAX);
    body = malloc(DOCKER_RESPONSE_MAX);
    if (!resp || !body)
        goto done;
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0)
        goto done;
    pathlen = strlen(g_docker_socket);
    if (pathlen >= sizeof addr.sun_path)
        goto done;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, g_docker_socket, pathlen + 1);
    deadline = mono() + DOCKER_TIMEOUT;
    if (connect(fd, (const struct sockaddr *)&addr, sizeof addr) < 0) {
        int err = 0;
        socklen_t el = sizeof err;

        if (errno != EINPROGRESS && errno != EWOULDBLOCK)
            goto done;
        if (!wait_fd(fd, POLLOUT, deadline))
            goto done;
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) < 0 || err)
            goto done;
    }
    while (sent < sizeof req - 1) {
        ssize_t n = send(fd, req + sent, sizeof req - 1 - sent,
                         MSG_NOSIGNAL);

        if (n > 0) {
            sent += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (!wait_fd(fd, POLLOUT, deadline))
                goto done;
            continue;
        }
        goto done;
    }
    for (;;) {
        ssize_t n;

        if (total >= DOCKER_RESPONSE_MAX)
            break;
        n = recv(fd, resp + total, DOCKER_RESPONSE_MAX - total, 0);
        if (n > 0) {
            total += (size_t)n;
            continue;
        }
        if (n == 0)
            break;
        if (errno == EINTR)
            continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            if (!wait_fd(fd, POLLIN, deadline))
                break;
            continue;
        }
        goto done;
    }
    close(fd);
    fd = -1;
    if (total > 0) {
        long blen = container_http_body(resp, total, body,
                                        DOCKER_RESPONSE_MAX);

        if (blen > 0) {
            int n = container_parse_docker(body, (size_t)blen, out, max);

            if (n > 0)
                result = n;
        }
    }
done:
    if (fd >= 0)
        close(fd);
    free(resp);
    free(body);
    return result;
}

static int podman_fetch(const char *path, container_entry_t *out, int max)
{
    char *buf;
    struct stat st;
    size_t total = 0;
    ssize_t n = 0;
    int fd, result = 0;

    if (max <= 0)
        return 0;
    fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return 0;
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return 0;
    }
    buf = malloc(PODMAN_FILE_MAX);
    if (!buf) {
        close(fd);
        return 0;
    }
    while (total < PODMAN_FILE_MAX) {
        n = read(fd, buf + total, PODMAN_FILE_MAX - total);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        total += (size_t)n;
    }
    close(fd);
    if (n >= 0 && total > 0) {
        int r = container_parse_podman(buf, total, out, max);

        if (r > 0)
            result = r;
    }
    free(buf);
    return result;
}

static void load_sources(void)
{
    static container_entry_t ent[CACHE_MAX];
    const char *home = getenv("HOME");
    int n, i;

    n = docker_fetch(ent, CACHE_MAX);
    for (i = 0; i < n; i++)
        cache_put(ent[i].id, ent[i].name);
    if (home && *home) {
        char path[MTOP_PATH_MAX];
        int r = snprintf(path, sizeof path,
                         "%s/.local/share/containers/storage/"
                         "overlay-containers/containers.json", home);

        if (r > 0 && (size_t)r < sizeof path) {
            n = podman_fetch(path, ent, CACHE_MAX);
            for (i = 0; i < n; i++)
                cache_put(ent[i].id, ent[i].name);
        }
    }
    n = podman_fetch("/var/lib/containers/storage/overlay-containers/"
                     "containers.json", ent, CACHE_MAX);
    for (i = 0; i < n; i++)
        cache_put(ent[i].id, ent[i].name);
}

/* ------------------------------------------------------------------ */
/* public lookup                                                       */
/* ------------------------------------------------------------------ */

const char *container_name(const char *id)
{
    char key[CONTAINER_ID_MAX + 1];
    cache_ent_t *e;
    double now, wait = RELOAD_PERIOD;

    if (!id || !valid_id(id))
        return "";
    /* Never touch host sockets or files for a synthetic proc root. */
    if (strcmp(proc_root(), "/proc") != 0)
        return "";
    lower_id(key, sizeof key, id);
    now = g_now();
    e = cache_lookup(key);
    if (e && (e->name[0] || now < e->retry))
        return e->name;
    /* Too soon after another load: unknown for now, and not remembered, so
     * that a container that has just started is asked for later. */
    if (g_have_loaded && now - g_loaded < RELOAD_PERIOD)
        return "";
    if (e)                      /* still unknown: ask less and less often */
        wait = e->wait * 2 < RETRY_MAX ? e->wait * 2 : RETRY_MAX;
    load_sources();
    g_loaded = g_now();
    g_have_loaded = 1;
    e = cache_lookup(key);
    if (e && e->name[0])
        return e->name;
    e = cache_put(key, "");
    e->wait = wait;
    e->retry = g_loaded + wait;
    return "";
}

void container_free(void)
{
    memset(g_cache, 0, sizeof g_cache);
    g_clock = 0;
    g_loaded = 0;
    g_have_loaded = 0;
}
