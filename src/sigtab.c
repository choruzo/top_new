/*
 * sigtab.c - the signals the menu and --signal know about, in menu order:
 * first the ones used every day, then the rest of the Linux signals.
 */
#include <signal.h>

#include "sigtab.h"

static const sig_entry_t table[] = {
    { SIGTERM,   "TERM",   "Terminate (can be caught)" },
    { SIGKILL,   "KILL",   "Kill (cannot be caught)" },
    { SIGHUP,    "HUP",    "Hang up / reload" },
    { SIGINT,    "INT",    "Interrupt (Ctrl-C)" },
    { SIGQUIT,   "QUIT",   "Quit and dump core" },
    { SIGSTOP,   "STOP",   "Stop (cannot be caught)" },
    { SIGCONT,   "CONT",   "Continue after a stop" },
    { SIGTSTP,   "TSTP",   "Terminal stop (Ctrl-Z)" },
    { SIGUSR1,   "USR1",   "User-defined signal 1" },
    { SIGUSR2,   "USR2",   "User-defined signal 2" },
    { SIGABRT,   "ABRT",   "Abort" },
    { SIGALRM,   "ALRM",   "Alarm clock" },
    { SIGPIPE,   "PIPE",   "Broken pipe" },
    { SIGCHLD,   "CHLD",   "Child state changed" },
    { SIGTTIN,   "TTIN",   "Background read from tty" },
    { SIGTTOU,   "TTOU",   "Background write to tty" },
    { SIGWINCH,  "WINCH",  "Terminal size changed" },
    { SIGSEGV,   "SEGV",   "Segmentation fault" },
    { SIGBUS,    "BUS",    "Bus error" },
    { SIGFPE,    "FPE",    "Floating-point error" },
    { SIGILL,    "ILL",    "Illegal instruction" },
    { SIGTRAP,   "TRAP",   "Trace/breakpoint trap" },
    { SIGSYS,    "SYS",    "Bad system call" },
    { SIGPROF,   "PROF",   "Profiling timer" },
    { SIGVTALRM, "VTALRM", "Virtual timer" },
    { SIGXCPU,   "XCPU",   "CPU time limit exceeded" },
    { SIGXFSZ,   "XFSZ",   "File size limit exceeded" },
    { SIGURG,    "URG",    "Urgent socket data" },
#ifdef SIGIO
    { SIGIO,     "IO",     "Asynchronous I/O" },
#endif
#ifdef SIGPWR
    { SIGPWR,    "PWR",    "Power failure" },
#endif
#ifdef SIGSTKFLT
    { SIGSTKFLT, "STKFLT", "Stack fault" },
#endif
};

#define NTABLE ((size_t)(sizeof table / sizeof table[0]))

const sig_entry_t *sig_table(size_t *n)
{
    if (n)
        *n = NTABLE;
    return table;
}

const char *sig_name(int sig)
{
    size_t i;

    for (i = 0; i < NTABLE; i++)
        if (table[i].sig == sig)
            return table[i].name;
    return NULL;
}

static unsigned char fold(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') ? (unsigned char)(c + 32) : c;
}

static int ieq(const char *a, const char *b)
{
    while (*a && *b) {
        if (fold((unsigned char)*a) != fold((unsigned char)*b))
            return 0;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

/* Decimal string; returns 0 if it is not made only of digits. */
static int parse_dec(const char *s, int *out)
{
    unsigned long v = 0;

    if (!*s)
        return 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9' || v > 100000000UL)
            return 0;
        v = v * 10 + (unsigned long)(*s - '0');
    }
    *out = (int)v;
    return 1;
}

int sig_from_name(const char *name)
{
    size_t i;
    int v;
    const char *n = name;

    if (!name || !*name)
        return -1;
    if (parse_dec(name, &v))
        return (v >= 1 && v <= 64) ? v : -1;
    if ((n[0] == 'S' || n[0] == 's') &&
        (n[1] == 'I' || n[1] == 'i') &&
        (n[2] == 'G' || n[2] == 'g'))
        n += 3;
    if (!*n)
        return -1;
    for (i = 0; i < NTABLE; i++)
        if (ieq(n, table[i].name))
            return table[i].sig;
    return -1;
}
