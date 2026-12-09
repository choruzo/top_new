/*
 * sigtab.c - signal names. Phase 3 contract stub with the two signals the
 * UI already uses; the data side completes the table.
 */
#include <signal.h>
#include <string.h>

#include "sigtab.h"

static const sig_entry_t table[] = {
    { SIGTERM, "TERM", "Terminate (can be handled)" },
    { SIGKILL, "KILL", "Kill (cannot be handled)" },
};

const sig_entry_t *sig_table(size_t *n)
{
    *n = sizeof table / sizeof table[0];
    return table;
}

const char *sig_name(int sig)
{
    size_t i;

    for (i = 0; i < sizeof table / sizeof table[0]; i++)
        if (table[i].sig == sig)
            return table[i].name;
    return NULL;
}

int sig_from_name(const char *name)
{
    size_t i;

    for (i = 0; i < sizeof table / sizeof table[0]; i++)
        if (strcmp(table[i].name, name) == 0)
            return table[i].sig;
    return -1;
}
