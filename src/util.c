/*
 * util.c - implementation of the small shared helpers.
 */
#define _GNU_SOURCE

#include "util.h"

#include <ctype.h>
#include <fcntl.h>
#include <pwd.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

void proc_root_set(const char *root)
{
    size_t len;

    if (!root || !*root)
        root = "/proc";
    len = strlen(root);
    if (len >= sizeof g_proc_root)
        len = sizeof g_proc_root - 1;
    memcpy(g_proc_root, root, len);
    g_proc_root[len] = '\0';
    while (len > 1 && g_proc_root[len - 1] == '/')
        g_proc_root[--len] = '\0';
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

static struct uname_ent *g_unames;
static int g_nunames, g_capunames;

const char *user_of(uid_t uid)
{
    int i;

    for (i = 0; i < g_nunames; i++)
        if (g_unames[i].uid == uid)
            return g_unames[i].name;

    if (g_nunames == g_capunames) {
        int cap = g_capunames ? g_capunames * 2 : 32;
        struct uname_ent *p = realloc(g_unames, (size_t)cap * sizeof *p);
        if (!p)
            return "?";
        g_unames = p;
        g_capunames = cap;
    }

    {
        struct passwd pw, *res = NULL;
        char buf[1024];

        if (getpwuid_r(uid, &pw, buf, sizeof buf, &res) == 0 && res)
            snprintf(g_unames[g_nunames].name, sizeof g_unames[g_nunames].name,
                     "%s", res->pw_name);
        else
            snprintf(g_unames[g_nunames].name, sizeof g_unames[g_nunames].name,
                     "%u", (unsigned)uid);
    }
    g_unames[g_nunames].uid = uid;
    return g_unames[g_nunames++].name;
}

void user_cache_free(void)
{
    free(g_unames);
    g_unames = NULL;
    g_nunames = 0;
    g_capunames = 0;
}
