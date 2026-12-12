/*
 * view.c - filtered process list over a snapshot (see view.h).
 */
#include "view.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cmdline.h"
#include "procinfo.h"
#include "watch.h"

static unsigned *g_idx;         /* indices into snapshot procs */
static size_t g_n, g_cap;

static char g_text[VIEW_TEXT_MAX];      /* as typed            */
static unsigned char g_needle[VIEW_TEXT_MAX];  /* lower case   */
static int g_fail[VIEW_TEXT_MAX];       /* KMP failure table   */
static size_t g_nlen;

static int g_user_on;
static uid_t g_user;
static int g_hide_k;
static int g_cmdline;
static int g_only_watched;
static char g_cgroup[VIEW_CGROUP_MAX];  /* as given, "" = off */
static int g_cgroup_on;

static unsigned char lower(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') ? (unsigned char)(c + 32) : c;
}

void view_set_text(const char *text)
{
    size_t i, k;

    snprintf(g_text, sizeof g_text, "%s", text ? text : "");
    g_nlen = strlen(g_text);
    for (i = 0; i < g_nlen; i++)
        g_needle[i] = lower((unsigned char)g_text[i]);

    /* failure table: longest proper border of needle[0..i] */
    if (g_nlen)
        g_fail[0] = 0;
    for (i = 1, k = 0; i < g_nlen; i++) {
        while (k > 0 && g_needle[i] != g_needle[k])
            k = (size_t)g_fail[k - 1];
        if (g_needle[i] == g_needle[k])
            k++;
        g_fail[i] = (int)k;
    }
}

const char *view_text(void)
{
    return g_text;
}

void view_set_user(int on, uid_t uid)
{
    g_user_on = on != 0;
    g_user = uid;
}

int view_user(uid_t *uid)
{
    if (g_user_on && uid)
        *uid = g_user;
    return g_user_on;
}

void view_set_hide_kthreads(int on) { g_hide_k = on != 0; }
int view_hide_kthreads(void)        { return g_hide_k; }
void view_set_cmdline(int on)       { g_cmdline = on != 0; }
int view_cmdline(void)              { return g_cmdline; }

void view_set_only_watched(int on)  { g_only_watched = on != 0; }
int view_only_watched(void)         { return g_only_watched; }

void view_set_cgroup(const char *path)
{
    snprintf(g_cgroup, sizeof g_cgroup, "%s", path ? path : "");
    g_cgroup_on = g_cgroup[0] != '\0';
}

const char *view_cgroup(void) { return g_cgroup; }

unsigned view_needs(void) { return g_cgroup_on ? PROC_NEED_CGROUP : 0; }

int view_filtered(void)
{
    return g_nlen > 0 || g_user_on || g_hide_k || g_only_watched ||
           g_cgroup_on;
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
 * Cgroup filter. An absolute path ("/a/b") is compared with the full cgroup
 * path, so "/a/b" matches "/a/b" and "/a/b/c" but not "/a/bc". A path
 * without a leading '/' is the short display form returned by cgroup_get()
 * (what the cgroups panel and the UI pass); it matches the same short form
 * and, because the short form only keeps two components, also a full path
 * that contains it at component boundaries, so a child of a deep cgroup is
 * still below its group. An unknown cgroup never matches.
 */
static int cgroup_matches(const proc_t *p)
{
    const char *want = g_cgroup;
    const char *cg;
    size_t wl;

    if (!g_cgroup_on)
        return 1;
    while (*want == '/')
        want++;
    wl = strlen(want);
    while (wl > 0 && want[wl - 1] == '/')
        wl--;
    if (g_cgroup[0] == '/') {
        cg = cgroup_get_full(p->pid, p->starttime);
        if (!cg || !*cg)
            return 0;                   /* unknown cgroup */
        while (*cg == '/')
            cg++;
        if (wl == 0)
            return 1;                   /* "/" matches every known cgroup */
        return path_prefix(cg, want, wl);
    }
    cg = cgroup_get(p->pid, p->starttime);
    if (cg && path_prefix(cg, want, wl))
        return 1;
    cg = cgroup_get_full(p->pid, p->starttime);
    if (!cg || !*cg)
        return 0;
    while (*cg == '/')
        cg++;
    return path_component(cg, want, wl);
}

/* One pass over hay: does it contain the needle (ASCII case folded)? */
static int contains(const char *hay)
{
    const unsigned char *h = (const unsigned char *)hay;
    size_t k = 0;

    for (; *h; h++) {
        unsigned char c = lower(*h);

        while (k > 0 && c != g_needle[k])
            k = (size_t)g_fail[k - 1];
        if (c == g_needle[k] && ++k == g_nlen)
            return 1;
    }
    return 0;
}

static int matches(const proc_t *p)
{
    if (g_only_watched && !watch_contains_id(p->pid, p->starttime))
        return 0;
    if (g_user_on && p->uid != g_user)
        return 0;
    if (g_hide_k && (p->flags & PROC_F_KTHREAD))
        return 0;
    if (!cgroup_matches(p))
        return 0;
    if (g_nlen == 0)
        return 1;
    if (contains(p->comm))
        return 1;
    if (g_cmdline && !(p->flags & PROC_F_KTHREAD)) {
        const char *cl = cmdline_get(p->pid, p->starttime);
        if (cl && contains(cl))
            return 1;
    }
    return 0;
}

void view_build(const snapshot_t *s)
{
    size_t i;

    if (s->nprocs > g_cap) {
        size_t cap = g_cap ? g_cap : 256;
        unsigned *p;

        while (cap < s->nprocs)
            cap *= 2;
        p = realloc(g_idx, cap * sizeof *p);
        if (!p) {                       /* keep the old view */
            if (g_n > s->nprocs)
                g_n = s->nprocs;
            return;
        }
        g_idx = p;
        g_cap = cap;
    }
    g_n = 0;
    for (i = 0; i < s->nprocs; i++)
        if (matches(&s->procs[i]))
            g_idx[g_n++] = (unsigned)i;
}

size_t view_count(void)
{
    return g_n;
}

const proc_t *view_get(const snapshot_t *s, size_t i)
{
    if (i >= g_n || g_idx[i] >= s->nprocs)
        return NULL;
    return &s->procs[g_idx[i]];
}

int view_find_pid(const snapshot_t *s, int pid)
{
    size_t i;

    for (i = 0; i < g_n; i++)
        if (g_idx[i] < s->nprocs && s->procs[g_idx[i]].pid == pid)
            return (int)i;
    return -1;
}

const char *view_command(const proc_t *p, char *buf, size_t n)
{
    if (g_cmdline) {
        const char *cl;

        if (p->flags & PROC_F_KTHREAD) {
            snprintf(buf, n, "[%s]", p->comm);
            return buf;
        }
        cl = cmdline_get(p->pid, p->starttime);
        if (cl && *cl)
            return cl;
    }
    return p->comm;
}

void view_free(void)
{
    free(g_idx);
    g_idx = NULL;
    g_n = g_cap = 0;
}
