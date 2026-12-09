/*
 * util.c - implementation of the small shared helpers.
 */
#define _GNU_SOURCE

#include "util.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/vfs.h>
#include <time.h>
#include <unistd.h>

/* ------------------------------------------------------------------ */
/* system constants                                                    */
/* ------------------------------------------------------------------ */

static sysconst_t g_sysconst;

/*
 * Count the "cpuN" lines of <proc_root>/stat. This is the authoritative
 * source so a fixture or a future --proc-root does not depend on the host's
 * CPU count; sysconf() is only the fallback when the file is unavailable.
 */
static long count_cpus_from_stat(void)
{
    char path[MTOP_PATH_MAX], line[256];
    FILE *f;
    long n = 0;

    if (proc_path(path, sizeof path, "stat") != 0)
        return 0;
    f = fopen(path, "r");
    if (!f)
        return 0;
    while (fgets(line, sizeof line, f) != NULL)
        if (strncmp(line, "cpu", 3) == 0 && isdigit((unsigned char)line[3]))
            n++;
    fclose(f);
    return n;
}

void sysconst_init(void)
{
    g_sysconst.hz = sysconf(_SC_CLK_TCK);
    if (g_sysconst.hz <= 0)
        g_sysconst.hz = 100;

    g_sysconst.page_size = sysconf(_SC_PAGESIZE);
    if (g_sysconst.page_size <= 0)
        g_sysconst.page_size = 4096;

    g_sysconst.ncpu = count_cpus_from_stat();
    if (g_sysconst.ncpu <= 0) {
        g_sysconst.ncpu = sysconf(_SC_NPROCESSORS_ONLN);
        if (g_sysconst.ncpu <= 0)
            g_sysconst.ncpu = 1;
    }
}

const sysconst_t *sysconst(void)
{
    return &g_sysconst;
}

/* ------------------------------------------------------------------ */
/* basic helpers                                                       */
/* ------------------------------------------------------------------ */

double mono(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

ssize_t slurp(const char *path, char *buf, size_t cap)
{
    int fd = open(path, O_RDONLY);
    ssize_t n;

    if (fd < 0)
        return -1;
    n = read(fd, buf, cap - 1);
    close(fd);
    if (n < 0)
        return -1;
    buf[n] = '\0';
    return n;
}

ssize_t slurp_at(int dirfd, const char *rel, char *buf, size_t cap)
{
    int fd = openat(dirfd, rel, O_RDONLY | O_CLOEXEC);
    ssize_t n;

    if (fd < 0)
        return -1;
    /* One read is enough: /proc files are small and seq_file returns the
     * whole buffer we ask for. */
    n = read(fd, buf, cap - 1);
    close(fd);
    if (n < 0)
        return -1;
    buf[n] = '\0';
    return n;
}

int is_all_digits(const char *s)
{
    if (!*s)
        return 0;
    for (; *s; s++)
        if (!isdigit((unsigned char)*s))
            return 0;
    return 1;
}

/* ------------------------------------------------------------------ */
/* /proc path hook                                                     */
/* ------------------------------------------------------------------ */

static char g_proc_root[MTOP_PATH_MAX] = "/proc";
static int g_proc_root_ready;
/* Bumped whenever the root changes, so cached handles below are reopened. */
static unsigned g_proc_root_gen;

void proc_root_set(const char *root)
{
    size_t len;

    if (!root || !*root)
        root = "/proc";
    len = strlen(root);
    if (len >= sizeof g_proc_root)
        len = sizeof g_proc_root - 1;
    if (strncmp(g_proc_root, root, len) != 0 || g_proc_root[len] != '\0') {
        memcpy(g_proc_root, root, len);
        g_proc_root[len] = '\0';
        while (len > 1 && g_proc_root[len - 1] == '/')
            g_proc_root[--len] = '\0';
        g_proc_root_gen++;
    }
    g_proc_root_ready = 1;
}

const char *proc_root(void)
{
    if (!g_proc_root_ready) {
        const char *env = getenv("MTOP_PROC_ROOT");
        proc_root_set(env && *env ? env : "/proc");
    }
    return g_proc_root;
}

int proc_root_fd(void)
{
    static int fd = -1;
    static unsigned fd_gen = ~0u;

    if (fd >= 0 && fd_gen == g_proc_root_gen)
        return fd;
    if (fd >= 0)
        close(fd);
    fd = open(proc_root(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    fd_gen = g_proc_root_gen;
    return fd;
}

int proc_root_is_procfs(void)
{
#ifndef PROC_SUPER_MAGIC
#define PROC_SUPER_MAGIC 0x9fa0
#endif
    static int is_procfs = -1;
    static unsigned fs_gen = ~0u;
    struct statfs s;

    if (is_procfs >= 0 && fs_gen == g_proc_root_gen)
        return is_procfs;
    is_procfs = 0;
    if (proc_root_fd() >= 0 && fstatfs(proc_root_fd(), &s) == 0 &&
        (unsigned long)s.f_type == (unsigned long)PROC_SUPER_MAGIC)
        is_procfs = 1;
    fs_gen = g_proc_root_gen;
    return is_procfs;
}

int proc_path(char *buf, size_t cap, const char *fmt, ...)
{
    va_list ap;
    int n, m;

    n = snprintf(buf, cap, "%s/", proc_root());
    if (n < 0 || (size_t)n >= cap)
        return -1;

    va_start(ap, fmt);
    m = vsnprintf(buf + n, cap - (size_t)n, fmt, ap);
    va_end(ap);
    if (m < 0 || (size_t)m >= cap - (size_t)n)
        return -1;
    return 0;
}

/* ------------------------------------------------------------------ */
/* user name cache                                                     */
/* ------------------------------------------------------------------ */

struct uname_ent {
    uid_t uid;
    char name[32];
};

/*
 * Entries are allocated one by one and only the pointer array grows, so a
 * name returned by user_of() stays valid until user_cache_free() even when
 * later calls add more users.
 */
static struct uname_ent **g_unames;
static int g_nunames, g_capunames;

const char *user_of(uid_t uid)
{
    struct uname_ent *e;
    int i;

    for (i = 0; i < g_nunames; i++)
        if (g_unames[i]->uid == uid)
            return g_unames[i]->name;

    if (g_nunames == g_capunames) {
        int cap = g_capunames ? g_capunames * 2 : 32;
        struct uname_ent **p = realloc(g_unames, (size_t)cap * sizeof *p);
        if (!p)
            return "?";
        g_unames = p;
        g_capunames = cap;
    }
    e = malloc(sizeof *e);
    if (!e)
        return "?";

    {
        struct passwd pw, *res = NULL;
        char buf[1024];

        if (getpwuid_r(uid, &pw, buf, sizeof buf, &res) == 0 && res)
            snprintf(e->name, sizeof e->name, "%s", res->pw_name);
        else
            snprintf(e->name, sizeof e->name, "%u", (unsigned)uid);
    }
    e->uid = uid;
    g_unames[g_nunames++] = e;
    return e->name;
}

void user_cache_free(void)
{
    int i;

    for (i = 0; i < g_nunames; i++)
        free(g_unames[i]);
    free(g_unames);
    g_unames = NULL;
    g_nunames = 0;
    g_capunames = 0;
}

/*
 * Resolve a user name or a numeric uid once, so the UI can turn
 * config_t.user into a uid_t and then filter by comparing uids. Accepts only
 * a complete decimal number or an existing account; no validation that the
 * account "should" be there (config.c deliberately allows any string).
 */
int user_lookup(const char *name_or_uid, uid_t *out)
{
    struct passwd pw, *res = NULL;
    char buf[1024];

    if (!name_or_uid || !*name_or_uid || !out)
        return -1;

    if (is_all_digits(name_or_uid)) {
        char *end;
        unsigned long v;

        errno = 0;
        v = strtoul(name_or_uid, &end, 10);
        if (errno == ERANGE || *end != '\0' ||
            v > (unsigned long)(uid_t)-1)
            return -1;
        *out = (uid_t)v;
        return 0;
    }

    if (getpwnam_r(name_or_uid, &pw, buf, sizeof buf, &res) != 0 || !res)
        return -1;
    *out = pw.pw_uid;
    return 0;
}
