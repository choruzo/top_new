/*
 * cgroup.c - cgroup paths (/proc/<pid>/cgroup) cached per
 * (pid, starttime). The UI asks only for the rows it shows, so a frame pays
 * one openat()+read() per visible process the first time and a hash lookup
 * afterwards. Everything lives in fixed-size static storage: the cache never
 * grows beyond CGROUP_MAX_ENTRIES texts of at most CGROUP_TEXT_MAX bytes.
 */
#define _GNU_SOURCE

#include "procinfo.h"
#include "procdata.h"

#include <string.h>
#include <unistd.h>

#include "util.h"

#define CGROUP_MAX_ENTRIES 1024
#define CGROUP_TEXT_MAX 1024 /* stored bytes, NUL included         */
#define CGROUP_ARENA_SIZE (CGROUP_MAX_ENTRIES * CGROUP_TEXT_MAX)
#define CGROUP_HASH_SIZE (CGROUP_MAX_ENTRIES * 2) /* power of two       */

/* Two arenas: gc() compacts into the other one and then swaps. */
static char g_arena_a[CGROUP_ARENA_SIZE];
static char g_arena_b[CGROUP_ARENA_SIZE];
static char *g_arena = g_arena_a;
static size_t g_arena_used;

typedef struct {
    int pid; /* 0 = free slot                          */
    unsigned long long starttime;
    size_t off;        /* offset into g_arena                    */
    unsigned len;      /* bytes, NUL included                    */
    unsigned last_use; /* LRU clock, bumped by every get()       */
    unsigned seen;     /* gc mark generation                     */
} cgroup_ent_t;

static cgroup_ent_t g_ent[CGROUP_MAX_ENTRIES];
static size_t g_n;                   /* live entries            */
static int g_hash[CGROUP_HASH_SIZE]; /* entry index + 1, 0 empty */
static unsigned g_clock;
static unsigned g_seen_gen;

static unsigned hash_key(int pid, unsigned long long starttime)
{
    unsigned long long h = (unsigned long long)(unsigned)pid;

    h *= 0x9E3779B97F4A7C15ULL;
    h ^= starttime * 0xff51afd7ed558ccdULL;
    h ^= h >> 33;
    return (unsigned)(h & (CGROUP_HASH_SIZE - 1));
}

static void hash_rebuild(void)
{
    size_t i;

    memset(g_hash, 0, sizeof g_hash);
    for (i = 0; i < CGROUP_MAX_ENTRIES; i++) {
        const cgroup_ent_t *e = &g_ent[i];
        unsigned h;

        if (!e->pid)
            continue;
        h = hash_key(e->pid, e->starttime);
        while (g_hash[h])
            h = (h + 1) & (CGROUP_HASH_SIZE - 1);
        g_hash[h] = (int)i + 1;
    }
}

static cgroup_ent_t *cache_find(int pid, unsigned long long starttime)
{
    unsigned h = hash_key(pid, starttime);

    for (;;) {
        int slot = g_hash[h];
        cgroup_ent_t *e;

        if (!slot)
            return NULL;
        e = &g_ent[slot - 1];
        if (e->pid == pid && e->starttime == starttime)
            return e;
        h = (h + 1) & (CGROUP_HASH_SIZE - 1);
    }
}

static void remove_entry(cgroup_ent_t *e)
{
    e->pid = 0;
    g_n--;
}

/* Drop the least recently used entry when the entry table is full. */
static void evict_lru(void)
{
    unsigned best = ~0u;
    size_t i, victim = 0;

    for (i = 0; i < CGROUP_MAX_ENTRIES; i++) {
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
 * from cgroup_gc(), which is allowed to invalidate returned pointers.
 */
static void arena_compact(void)
{
    char *dst = (g_arena == g_arena_a) ? g_arena_b : g_arena_a;
    size_t i, used = 0;

    for (i = 0; i < CGROUP_MAX_ENTRIES; i++) {
        cgroup_ent_t *e = &g_ent[i];

        if (!e->pid)
            continue;
        memcpy(dst + used, g_arena + e->off, e->len);
        e->off = used;
        used += e->len;
    }
    g_arena = dst;
    g_arena_used = used;
}

/*
 * Short display form: the last two components, without the leading '/'.
 * The pointer is inside the full text, so it stays valid for as long as
 * cgroup_get_full() would.
 */
static const char *short_of(const char *full)
{
    const char *p = full, *last, *prev;

    if (!*p)
        return p;
    if (*p == '/')
        p++;
    if (!*p)
        return full;            /* "/" keeps its only character */
    last = strrchr(p, '/');
    if (!last)
        return p;               /* one component */
    prev = last;
    while (prev > p && prev[-1] != '/')
        prev--;
    return prev;
}

const char *cgroup_get_full(int pid, unsigned long long starttime)
{
    char raw[4096], container[64];
    size_t len, slot, i;
    cgroup_ent_t *e;

    if (pid <= 0)
        return "";

    e = cache_find(pid, starttime);
    if (e) {
        e->last_use = ++g_clock;
        return g_arena + e->off;
    }

    if (pd_cgroup(pid, raw, sizeof raw, container) != PI_YES)
        raw[0] = 0;
    /* For v1 choose the longest hierarchy path; v2 is already a path. */
    if (raw[0] != '/' && raw[0]) {
        char best[4096] = "", *line = raw;
        while (line && *line) {
            char *end = strchr(line, '\n'), *a, *b;
            if (end)
                *end = 0;
            a = strchr(line, ':');
            b = a ? strchr(a + 1, ':') : NULL;
            if (b && strlen(b + 1) > strlen(best))
                memcpy(best, b + 1, strlen(b + 1) + 1);
            line = end ? end + 1 : NULL;
        }
        memcpy(raw, best, strlen(best) + 1);
    }
    /* Keep a full, absolute path: the view filter compares it component by
     * component (so "/a/b" does not match "/a/bc"). */
    if (raw[0] && raw[0] != '/' && strlen(raw) + 1 < sizeof raw) {
        memmove(raw + 1, raw, strlen(raw) + 1);
        raw[0] = '/';
    }
    len = strlen(raw);
    while (len > 1 && raw[len - 1] == '/')
        raw[--len] = 0;
    if (len >= CGROUP_TEXT_MAX)
        len = CGROUP_TEXT_MAX - 1;
    raw[len] = 0;

    if (g_n >= CGROUP_MAX_ENTRIES)
        evict_lru();
    slot = CGROUP_MAX_ENTRIES;
    for (i = 0; i < CGROUP_MAX_ENTRIES; i++) {
        if (!g_ent[i].pid) {
            slot = i;
            break;
        }
    }
    if (slot == CGROUP_MAX_ENTRIES)
        return "";
    if (g_arena_used + len + 1 > CGROUP_ARENA_SIZE)
        return ""; /* bounded: show unknown, never grow */

    e = &g_ent[slot];
    e->pid = pid;
    e->starttime = starttime;
    e->off = g_arena_used;
    e->len = (unsigned)(len + 1);
    e->last_use = ++g_clock;
    e->seen = g_seen_gen;
    memcpy(g_arena + g_arena_used, raw, len + 1);
    g_arena_used += len + 1;
    g_n++;
    hash_rebuild();
    return g_arena + e->off;
}

const char *cgroup_get(int pid, unsigned long long starttime)
{
    const char *full = cgroup_get_full(pid, starttime);

    return full ? short_of(full) : "";
}

void cgroup_gc(const proc_t *procs, size_t n)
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
        cgroup_ent_t *e = cache_find(procs[i].pid, procs[i].starttime);

        if (e)
            e->seen = g_seen_gen;
    }
    for (i = 0; i < CGROUP_MAX_ENTRIES; i++) {
        cgroup_ent_t *e = &g_ent[i];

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

void cgroup_free(void)
{
    size_t i;

    for (i = 0; i < CGROUP_MAX_ENTRIES; i++)
        g_ent[i].pid = 0;
    g_n = 0;
    g_arena = g_arena_a;
    g_arena_used = 0;
    g_clock = 0;
    g_seen_gen = 0;
    memset(g_hash, 0, sizeof g_hash);
}

/* path == want or path starts with want followed by a component boundary. */
static int path_prefix(const char *path, const char *want, size_t wl)
{
    if (!wl)
        return 1;
    if (strncmp(path, want, wl) != 0)
        return 0;
    return path[wl] == '\0' || path[wl] == '/';
}

/* want appears in path at component boundaries (also as a suffix). */
static int path_component(const char *path, const char *want, size_t wl)
{
    const char *p = path;

    if (!wl)
        return 1;
    while ((p = strstr(p, want)) != NULL) {
        if ((p == path || p[-1] == '/') &&
            (p[wl] == '\0' || p[wl] == '/'))
            return 1;
        p++;
    }
    return 0;
}

/*
 * Same rules as described in procinfo.h (cgroup_match). want is the path
 * as the user gave it.
 */
int cgroup_match(int pid, unsigned long long starttime, const char *want_in)
{
    const char *want = want_in ? want_in : "";
    const char *cg;
    size_t wl;

    while (*want == '/')
        want++;
    wl = strlen(want);
    while (wl > 0 && want[wl - 1] == '/')
        wl--;
    if (want_in && want_in[0] == '/') {
        cg = cgroup_get_full(pid, starttime);
        if (!cg || !*cg)
            return 0;                   /* unknown cgroup */
        while (*cg == '/')
            cg++;
        if (wl == 0)
            return 1;                   /* "/" matches every known cgroup */
        return path_prefix(cg, want, wl);
    }
    cg = cgroup_get(pid, starttime);
    if (cg && path_prefix(cg, want, wl))
        return 1;
    cg = cgroup_get_full(pid, starttime);
    if (!cg || !*cg)
        return 0;
    while (*cg == '/')
        cg++;
    return path_component(cg, want, wl);
}
