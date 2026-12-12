/*
 * panel.c - registry of panel kinds.
 */
#include "panel.h"

#include <string.h>

static const panel_ops_t *const KINDS[] = {
    &PANEL_HEADER, &PANEL_CPU, &PANEL_MEM, &PANEL_TOPMEM, &PANEL_PROCS,
    &PANEL_WATCH, &PANEL_GUARD, &PANEL_DETAIL, &PANEL_DISK, &PANEL_NET,
    &PANEL_PSI, &PANEL_TEMP, &PANEL_CGROUPS, &PANEL_GRAPH, &PANEL_GPU,
};

const panel_ops_t *panel_find(const char *name, size_t len)
{
    size_t i;

    for (i = 0; i < sizeof KINDS / sizeof KINDS[0]; i++)
        if (strlen(KINDS[i]->name) == len &&
            strncmp(KINDS[i]->name, name, len) == 0)
            return KINDS[i];
    return NULL;
}

const char *panel_names(void)
{
    return "header cpu mem topmem procs watch guard detail disk net psi "
           "temp cgroups graph gpu";
}
