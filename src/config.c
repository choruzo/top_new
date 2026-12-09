/*
 * config.c - STUB for the phase 1 contract in config.h. Returns defaults and
 * ignores files; the real parser replaces this file.
 */
#include "config.h"

#include <stdio.h>
#include <string.h>

void config_defaults(config_t *c)
{
    memset(c, 0, sizeof *c);
    c->sort_desc = CONFIG_AUTO;
    c->delay = 2.0;
    c->colors = CONFIG_COLOR_AUTO;
    c->ascii = CONFIG_AUTO;
    c->mouse = CONFIG_AUTO;
}

int config_load(config_t *c, const char *path, char *err, size_t errcap)
{
    (void)c; (void)path;
    if (errcap)
        err[0] = '\0';
    return 0;
}

int config_set(config_t *c, const char *key, const char *value,
               char *err, size_t errcap)
{
    (void)c; (void)value;
    snprintf(err, errcap, "unknown key: %s", key);
    return -1;
}
