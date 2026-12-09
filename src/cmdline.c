/*
 * cmdline.c - full command lines (/proc/<pid>/cmdline) cached per
 * (pid, starttime). The UI asks only for the rows it shows, so a frame pays
 * one openat()+read() per visible process the first time and a hash lookup
 * afterwards. Everything lives in fixed-size static storage: the cache never
 * grows beyond CMDLINE_MAX_ENTRIES texts of at most CMDLINE_TEXT_MAX bytes.
 */
#define _GNU_SOURCE

#include "cmdline.h"

#include <string.h>
#include <unistd.h>

#include "util.h"

#define CMDLINE_MAX_ENTRIES 1024
#define CMDLINE_TEXT_MAX    1024        /* stored bytes, NUL included         */
#define CMDLINE_ARENA_SIZE  (CMDLINE_MAX_ENTRIES * CMDLINE_TEXT_MAX)
#define CMDLINE_HASH_SIZE   (CMDLINE_MAX_ENTRIES * 2)   /* power of two       */

/* Two arenas: gc() compacts into the other one and then swaps. */
static char g_arena_a[CMDLINE_ARENA_SIZE];
static char g_arena_b[CMDLINE_ARENA_SIZE];
static char *g_arena = g_arena_a;
static size_t g_arena_used;

typedef struct {
    int pid;                        /* 0 = free slot                          */
    unsigned long long starttime;
    size_t off;                     /* offset into g_arena                    */
    unsigned len;                   /* bytes, NUL included                    */
    unsigned last_use;              /* LRU clock, bumped by every get()       */
    unsigned seen;                  /* gc mark generation                     */
} cmdline_ent_t;

static cmdline_ent_t g_ent[CMDLINE_MAX_ENTRIES];
static size_t g_n;                              /* live entries            */
static int g_hash[CMDLINE_HASH_SIZE];           /* entry index + 1, 0 empty */
static unsigned g_clock;
static unsigned g_seen_gen;

static unsigned hash_key(int pid, unsigned long long starttime)
{
    unsigned long long h = (unsigned long long)(unsigned)pid;

    h *= 0x9E3779B97F4A7C15ULL;
    h ^= starttime * 0xff51afd7ed558ccdULL;
    h ^= h >> 33;
    return (unsigned)(h & (CMDLINE_HASH_SIZE - 1));
}

static void hash_rebuild(void)
{
    size_t i;

    memset(g_hash, 0, sizeof g_hash);
    for (i = 0; i < CMDLINE_MAX_ENTRIES; i++) {
        const cmdline_ent_t *e = &g_ent[i];
        unsigned h;

        if (!e->pid)
            continue;
        h = hash_key(e->pid, e->starttime);
        while (g_hash[h])
            h = (h + 1) & (CMDLINE_HASH_SIZE - 1);
        g_hash[h] = (int)i + 1;
    }
}

static cmdline_ent_t *cache_find(int pid, unsigned long long starttime)
{
    unsigned h = hash_key(pid, starttime);

    for (;;) {
        int slot = g_hash[h];
        cmdline_ent_t *e;

        if (!slot)
            return NULL;
        e = &g_ent[slot - 1];
        if (e->pid == pid && e->starttime == starttime)
            return e;
        h = (h + 1) & (CMDLINE_HASH_SIZE - 1);
    }
}

static void remove_entry(cmdline_ent_t *e)
{
    e->pid = 0;
    g_n--;
}

/* Drop the least recently used entry when the entry table is full. */
static void evict_lru(void)
{
    unsigned best = ~0u;
    size_t i, victim = 0;

    for (i = 0; i < CMDLINE_MAX_ENTRIES; i++) {
        if (g_ent[i].pid && g_ent[i].last_use < best) {
            best = g_ent[i].last_use;
            victim = i;
        }
    }
    if (g_ent[victim].pid) {
        remove_entry(&g_ent[victim]);
        hash_rebuild();
    }
}

/*
 * Pack the live texts from the current arena into the other one. Only called
 * from cmdline_gc(), which is allowed to invalidate returned pointers.
 */
static void arena_compact(void)
{
    char *dst = (g_arena == g_arena_a) ? g_arena_b : g_arena_a;
    size_t i, used = 0;

    for (i = 0; i < CMDLINE_MAX_ENTRIES; i++) {
        cmdline_ent_t *e = &g_ent[i];

        if (!e->pid)
            continue;
        memcpy(dst + used, g_arena + e->off, e->len);
        e->off = used;
        used += e->len;
    }
    g_arena = dst;
    g_arena_used = used;
}

/* Format pid into buf without snprintf; returns the number of digits. */
static size_t fmt_pid(char *buf, int pid)
{
    char tmp[12];
    size_t n = 0, i;
    unsigned v = (unsigned)pid;

    do {
        tmp[n++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    for (i = 0; i < n; i++)
        buf[i] = tmp[n - 1 - i];
    buf[n] = '\0';
    return n;
}

/*
 * Turn the raw /proc/<pid>/cmdline contents in s[0..n) into printable text:
 * NUL separators become spaces, control characters become '?', trailing
 * spaces go away and the result is cut at a UTF-8 character boundary with an
 * ASCII "..." when it does not fit. Returns the new length, NUL included, or
 * 0 when nothing is left (empty file, only separators).
 */
static size_t sanitize_cmdline(char *s, size_t n)
{
    const size_t content_max = CMDLINE_TEXT_MAX - 1 - 3; /* room for "..." */
    size_t in, out = 0;
    int truncated = 0;

    for (in = 0; in < n; in++) {
        unsigned char c = (unsigned char)s[in];

        if (out == content_max) {
            truncated = 1;
            break;
        }
        if (c == '\0') {
            c = ' ';
        } else if (c < 0x20 || c == 0x7f) {
            c = '?';
        }
        s[out++] = (char)c;
    }

    /* Trailing separators (the last NUL of the file becomes a space). */
    while (out > 0 && s[out - 1] == ' ')
        out--;
    if (out == 0)
        return 0;

    if (truncated) {
        /*
         * Do not leave half a UTF-8 sequence at the cut: drop trailing
         * continuation bytes and, if the last byte is a lead byte, that too.
         */
        while (out > 0) {
            unsigned char c = (unsigned char)s[out - 1];

            if ((c & 0xc0) == 0x80) {
                out--;
                continue;
            }
            if (c >= 0xc0)
                out--;
            break;
        }
        if (out == 0)
            return 0;
        s[out++] = '.';
        s[out++] = '.';
        s[out++] = '.';
    }
    s[out] = '\0';
    return out + 1;
}

const char *cmdline_get(int pid, unsigned long long starttime)
{
    char rel[32], raw[4096];
    size_t namelen, len, slot, i;
    cmdline_ent_t *e;
    int rootfd;

    if (pid <= 0)
        return NULL;

    e = cache_find(pid, starttime);
    if (e) {
        e->last_use = ++g_clock;
        return g_arena + e->off;
    }

    rootfd = proc_root_fd();
    if (rootfd < 0)
        return NULL;
    namelen = fmt_pid(rel, pid);
    memcpy(rel + namelen, "/cmdline", sizeof "/cmdline");

    /* One openat(rootfd, "pid/cmdline") and one read(), via the shared helper. */
    {
        ssize_t n = slurp_at(rootfd, rel, raw, sizeof raw);

        if (n <= 0)
            return NULL;            /* kernel thread, zombie, gone, denied */
        len = sanitize_cmdline(raw, (size_t)n);
    }
    if (len == 0)
        return NULL;                /* an empty command line means "none"  */

    if (g_n >= CMDLINE_MAX_ENTRIES)
        evict_lru();
    slot = CMDLINE_MAX_ENTRIES;
    for (i = 0; i < CMDLINE_MAX_ENTRIES; i++) {
        if (!g_ent[i].pid) {
            slot = i;
            break;
        }
    }
    if (slot == CMDLINE_MAX_ENTRIES)
        return NULL;
    if (g_arena_used + len > CMDLINE_ARENA_SIZE)
        return NULL;                /* bounded: degrade to comm, never grow */

    e = &g_ent[slot];
    e->pid = pid;
    e->starttime = starttime;
    e->off = g_arena_used;
    e->len = (unsigned)len;
    e->last_use = ++g_clock;
    e->seen = g_seen_gen;
    memcpy(g_arena + g_arena_used, raw, len);
    g_arena_used += len;
    g_n++;
    hash_rebuild();
    return g_arena + e->off;
}

void cmdline_gc(const proc_t *procs, size_t n)
{
    size_t i, live_bytes = 0;
    int removed = 0;

    if (g_n == 0) {
        /* Nothing is alive, so everything left in the arena is garbage. */
        g_arena_used = 0;
        return;
    }

    /*
     * Mark the entries that match a process still present in this frame.
     * A recycled pid has a different starttime, so its stale entry stays
     * unmarked and is dropped.
     */
    g_seen_gen++;
    for (i = 0; i < n; i++) {
        cmdline_ent_t *e = cache_find(procs[i].pid, procs[i].starttime);

        if (e)
            e->seen = g_seen_gen;
    }
    for (i = 0; i < CMDLINE_MAX_ENTRIES; i++) {
        cmdline_ent_t *e = &g_ent[i];

        if (!e->pid)
            continue;
        if (e->seen != g_seen_gen) {
            remove_entry(e);
            removed = 1;
        } else {
            live_bytes += e->len;
        }
    }
    if (removed)
        hash_rebuild();
    /*
     * Reclaim holes once they are worth the copy: at most 64 KiB of dead
     * text stays in the arena. Compaction is allowed here because gc() is
     * the documented invalidation point.
     */
    if (g_arena_used > live_bytes + 65536)
        arena_compact();
}

void cmdline_free(void)
{
    size_t i;

    for (i = 0; i < CMDLINE_MAX_ENTRIES; i++)
        g_ent[i].pid = 0;
    g_n = 0;
    g_arena = g_arena_a;
    g_arena_used = 0;
    g_clock = 0;
    g_seen_gen = 0;
    memset(g_hash, 0, sizeof g_hash);
}
