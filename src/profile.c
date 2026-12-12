/*
 * profile.c - saved profiles (see profile.h). Stub: contract only.
 */
#include "profile.h"

#include <stdio.h>

int profile_name_ok(const char *name)
{
    (void)name;
    return 0;
}

const char *profile_dir(char *buf, size_t cap, char *err, size_t errcap)
{
    (void)buf; (void)cap;
    snprintf(err, errcap, "profiles: not implemented");
    return NULL;
}

const char *profile_path(const char *name, char *buf, size_t cap,
                         char *err, size_t errcap)
{
    (void)name; (void)buf; (void)cap;
    snprintf(err, errcap, "profiles: not implemented");
    return NULL;
}

int profile_list(char names[][PROFILE_NAME_MAX], int max)
{
    (void)names; (void)max;
    return 0;
}

int profile_load(config_t *c, const char *main_path, const char *name,
                 char *err, size_t errcap)
{
    (void)c; (void)main_path; (void)name;
    snprintf(err, errcap, "profiles: not implemented");
    return -1;
}

int profile_save(const char *name, const char *const keys[],
                 const char *const values[], int n, char *err, size_t errcap)
{
    (void)name; (void)keys; (void)values; (void)n;
    snprintf(err, errcap, "profiles: not implemented");
    return -1;
}

int profile_delete(const char *name, char *err, size_t errcap)
{
    (void)name;
    snprintf(err, errcap, "profiles: not implemented");
    return -1;
}
