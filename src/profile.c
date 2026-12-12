/*
 * profile.c - saved profiles (see profile.h): names, listing, layered load,
 * save and delete. The file format and the atomic save come from config.c.
 */
#define _GNU_SOURCE

#include "profile.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Longest path we build for a profile file. */
#define PROFILE_PATH_MAX 4096

static char g_active[PROFILE_NAME_MAX];

static void set_err(char *err, size_t errcap, const char *fmt, ...)
{
    va_list ap;

    if (!err || errcap == 0)
        return;
    va_start(ap, fmt);
    vsnprintf(err, errcap, fmt, ap);
    va_end(ap);
}

int profile_name_ok(const char *name)
{
    size_t i, n;

    if (!name || !*name)
        return 0;
    n = strlen(name);
    if (n >= PROFILE_NAME_MAX)
        return 0;
    if (name[0] == '.')
        return 0;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)name[i];

        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-'))
            return 0;
    }
    return 1;
}

const char *profile_dir(char *buf, size_t cap, char *err, size_t errcap)
{
    char base[PROFILE_PATH_MAX];
    int n;

    if (!buf || cap == 0) {
        set_err(err, errcap, "invalid buffer for the profiles directory");
        return NULL;
    }
    if (!config_dir(base, sizeof base, err, errcap))
        return NULL;
    n = snprintf(buf, cap, "%s/profiles", base);
    if (n < 0 || (size_t)n >= cap) {
        set_err(err, errcap, "profiles path is too long");
        return NULL;
    }
    return buf;
}

const char *profile_path(const char *name, char *buf, size_t cap,
                         char *err, size_t errcap)
{
    char dir[PROFILE_PATH_MAX];
    int n;

    if (!profile_name_ok(name)) {
        set_err(err, errcap, "bad profile name '%s'", name ? name : "");
        return NULL;
    }
    if (!buf || cap == 0) {
        set_err(err, errcap, "invalid buffer for the profile path");
        return NULL;
    }
    if (!profile_dir(dir, sizeof dir, err, errcap))
        return NULL;
    n = snprintf(buf, cap, "%s/%s.rc", dir, name);
    if (n < 0 || (size_t)n >= cap) {
        set_err(err, errcap, "profiles path is too long");
        return NULL;
    }
    return buf;
}

static int cmp_names(const void *a, const void *b)
{
    return strcmp((const char *)a, (const char *)b);
}

int profile_list(char names[][PROFILE_NAME_MAX], int max)
{
    char dir[PROFILE_PATH_MAX], err[256];
    DIR *d;
    struct dirent *de;
    int count = 0;

    if (!names || max <= 0)
        return 0;
    if (!profile_dir(dir, sizeof dir, err, sizeof err))
        return 0;
    d = opendir(dir);
    if (!d)
        return 0;               /* a missing directory has no profiles */
    while ((de = readdir(d)) != NULL) {
        struct stat st;
        size_t len = strlen(de->d_name);
        const char *base = de->d_name;
        char name[PROFILE_NAME_MAX];

        if (len <= 3 || strcmp(base + len - 3, ".rc") != 0)
            continue;
        len -= 3;
        if (len == 0 || len >= PROFILE_NAME_MAX)
            continue;
        memcpy(name, base, len);
        name[len] = '\0';
        if (!profile_name_ok(name))
            continue;
        /* Regular files only: skip directories, devices and any symlink. */
        if (fstatat(dirfd(d), de->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0 ||
            !S_ISREG(st.st_mode))
            continue;
        if (count < max)
            snprintf(names[count], PROFILE_NAME_MAX, "%s", name);
        count++;
    }
    closedir(d);
    if (count > max)
        count = max;
    qsort(names, (size_t)count, PROFILE_NAME_MAX, cmp_names);
    return count;
}

int profile_load(config_t *c, const char *main_path, const char *name,
                 char *err, size_t errcap)
{
    char path[PROFILE_PATH_MAX];
    struct stat st;

    if (!c) {
        set_err(err, errcap, "invalid argument");
        return -1;
    }
    if (err && errcap)
        err[0] = '\0';
    config_defaults(c);
    if (config_load_ex(c, main_path, 1, err, errcap) != 0)
        return -1;
    if (!name || !*name)
        return 0;               /* no profile: do not follow c->profile */
    if (!profile_path(name, path, sizeof path, err, errcap))
        return -1;
    if (stat(path, &st) != 0) {
        if (errno == ENOENT) {
            char dir[PROFILE_PATH_MAX], derr[256];

            if (profile_dir(dir, sizeof dir, derr, sizeof derr))
                set_err(err, errcap, "profile '%s' not found in %s",
                        name, dir);
            else
                set_err(err, errcap, "profile '%s' not found", name);
        } else {
            set_err(err, errcap, "%s: %s", path, strerror(errno));
        }
        return -1;
    }
    if (!S_ISREG(st.st_mode)) {
        set_err(err, errcap, "%s: not a regular file", path);
        return -1;
    }
    return config_load_ex(c, path, 0, err, errcap);
}

int profile_save(const char *name, const char *const keys[],
                 const char *const values[], int n, char *err, size_t errcap)
{
    char path[PROFILE_PATH_MAX];

    if (!profile_path(name, path, sizeof path, err, errcap))
        return -1;
    /* config_write_keys() creates the directory 0700 and the file 0600. */
    return config_write_keys(path, keys, values, n, err, errcap);
}

int profile_delete(const char *name, char *err, size_t errcap)
{
    char path[PROFILE_PATH_MAX];

    if (!profile_path(name, path, sizeof path, err, errcap))
        return -1;
    if (unlink(path) != 0) {
        if (errno == ENOENT) {
            char dir[PROFILE_PATH_MAX], derr[256];

            if (profile_dir(dir, sizeof dir, derr, sizeof derr))
                set_err(err, errcap, "profile '%s' not found in %s",
                        name, dir);
            else
                set_err(err, errcap, "profile '%s' not found", name);
        } else {
            set_err(err, errcap, "%s: %s", path, strerror(errno));
        }
        return -1;
    }
    return 0;
}

const char *profile_active(void)
{
    return g_active;
}

void profile_set_active(const char *name)
{
    if (name && profile_name_ok(name))
        snprintf(g_active, sizeof g_active, "%s", name);
    else
        g_active[0] = '\0';
}
