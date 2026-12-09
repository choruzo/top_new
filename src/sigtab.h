/*
 * sigtab.h - signal names for the signals menu and the command line.
 */
#ifndef MTOP_SIGTAB_H
#define MTOP_SIGTAB_H

#include <stddef.h>

typedef struct {
    int sig;
    const char *name;       /* without "SIG": "TERM", "KILL"...        */
    const char *desc;       /* short English description for the menu */
} sig_entry_t;

/* Signals in menu order, most useful first (TERM, KILL, HUP, INT, STOP,
 * CONT, USR1, USR2, QUIT...). *n gets the count. */
const sig_entry_t *sig_table(size_t *n);

/* "TERM" for SIGTERM, NULL if unknown. */
const char *sig_name(int sig);

/* "TERM", "SIGTERM", "term" or "15" -> 15; -1 if unknown. */
int sig_from_name(const char *name);

#endif /* MTOP_SIGTAB_H */
