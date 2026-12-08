/*
 * mtop.c - a small, self-contained top(1) clone for Linux.
 *
 * No ncurses, no external libraries: everything comes straight from /proc.
 *
 *   /proc/stat            global CPU jiffies (per-line "cpu  user nice system idle ...")
 *   /proc/meminfo         MemTotal / MemFree / MemAvailable / Buffers / Cached / Swap*
 *   /proc/loadavg         the three load averages
 *   /proc/uptime          seconds since boot
 *   /proc/<pid>/stat      per-process CPU ticks, state, priority, nice, starttime, RSS
 *   /proc/<pid>/statm     size / resident / shared pages (VIRT, RES, SHR)
 *   /proc/<pid>/status    the "Uid:" line, for the USER column
 *
 * CPU percentages are deltas between two snapshots, so the first frame
 * shows 0.0 everywhere, exactly like the real top.
 *
 * Build:  make
 * Run:    ./mtop        (interactive)
 *         ./mtop -b -n 2 -d 1   (batch, two frames one second apart)
 *
 * Keys:   q quit | P cpu | M mem | T time | N pid | j/k or arrows move
 *         x kill | space pause | +/- delay | G bottom | g top | r refresh
 */

#define _GNU_SOURCE

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/types.h>

#define VERSION "0.1"

/* ------------------------------------------------------------------ */
/* small utilities                                                     */
/* ------------------------------------------------------------------ */

static long HZ;        /* clock ticks per second          */
static long PAGESZ;    /* page size in bytes              */
static long NCPU;      /* online CPUs                     */

static double mono(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static ssize_t slurp(const char *path, char *buf, size_t cap)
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

static int is_all_digits(const char *s)
{
    if (!*s)
        return 0;
    for (; *s; s++)
        if (!isdigit((unsigned char)*s))
            return 0;
    return 1;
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

static const char *user_of(uid_t uid)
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

/* ------------------------------------------------------------------ */
/* /proc/stat and /proc/meminfo                                        */
/* ------------------------------------------------------------------ */

typedef struct {
    unsigned long long user, nice, system, idle, iowait, irq, softirq, steal;
} cpustat_t;

typedef struct {
    unsigned long long total, free_, avail, buffers, cached, sreclaim;
    unsigned long long swap_total, swap_free;
} meminfo_t;

static cpustat_t g_cpu_now, g_cpu_prev;
static int g_have_cpu_prev;
static int g_have_proc_prev;

static unsigned long long cpu_total(const cpustat_t *c)
{
    return c->user + c->nice + c->system + c->idle +
           c->iowait + c->irq + c->softirq + c->steal;
}

static void read_cpustat(cpustat_t *c)
{
    char buf[4096];

    memset(c, 0, sizeof *c);
    if (slurp("/proc/stat", buf, sizeof buf) <= 0)
        return;

    /* first line: "cpu  user nice system idle iowait irq softirq steal ..." */
    sscanf(buf, "cpu %llu %llu %llu %llu %llu %llu %llu %llu",
           &c->user, &c->nice, &c->system, &c->idle,
           &c->iowait, &c->irq, &c->softirq, &c->steal);
}

static void read_meminfo(meminfo_t *m)
{
    char buf[8192];
    char *line;

    memset(m, 0, sizeof *m);
    if (slurp("/proc/meminfo", buf, sizeof buf) <= 0)
        return;

    for (line = strtok(buf, "\n"); line; line = strtok(NULL, "\n")) {
        unsigned long long v;

        if (sscanf(line, "MemTotal: %llu", &v) == 1)
            m->total = v;
        else if (sscanf(line, "MemFree: %llu", &v) == 1)
            m->free_ = v;
        else if (sscanf(line, "MemAvailable: %llu", &v) == 1)
            m->avail = v;
        else if (sscanf(line, "Buffers: %llu", &v) == 1)
            m->buffers = v;
        else if (sscanf(line, "Cached: %llu", &v) == 1)
            m->cached = v;
        else if (sscanf(line, "SReclaimable: %llu", &v) == 1)
            m->sreclaim = v;
        else if (sscanf(line, "SwapTotal: %llu", &v) == 1)
            m->swap_total = v;
        else if (sscanf(line, "SwapFree: %llu", &v) == 1)
            m->swap_free = v;
    }
}

/* ------------------------------------------------------------------ */
/* processes                                                           */
/* ------------------------------------------------------------------ */

typedef struct {
    int pid;
    char comm[64];
    char state;
    uid_t uid;
    long priority, nice;
    unsigned long long utime, stime;      /* cumulative ticks       */
    unsigned long long starttime;         /* ticks since boot       */
    unsigned long long vsize;             /* bytes                  */
    unsigned long long rss, shr;          /* bytes                  */
    double pcpu, pmem;
} proc_t;

typedef struct {
    int pid;
    unsigned long long starttime;
    unsigned long long ticks;
} prev_t;

static proc_t *g_procs;
static size_t g_nprocs, g_capprocs;
static prev_t *g_prevs;
static size_t g_nprevs;

static meminfo_t g_mem;
static double g_load[3], g_uptime;
static double g_cpu_pct[8];               /* us sy ni id wa hi si st */
static int g_nrun, g_nsleep, g_nstop, g_nzomb;

static int read_one_proc(int pid, proc_t *p)
{
    char path[64], buf[8192];
    char *lp, *rp;
    unsigned long long rss_pages = 0, res_pages = 0, shr_pages = 0;
    long prio = 0, nice = 0;
    int n;

    memset(p, 0, sizeof *p);
    p->pid = pid;

    snprintf(path, sizeof path, "/proc/%d/stat", pid);
    if (slurp(path, buf, sizeof buf) <= 0)
        return -1;

    lp = strchr(buf, '(');
    rp = strrchr(buf, ')');
    if (!lp || !rp || rp < lp)
        return -1;

    {
        size_t clen = (size_t)(rp - lp - 1);
        if (clen >= sizeof p->comm)
            clen = sizeof p->comm - 1;
        memcpy(p->comm, lp + 1, clen);
        p->comm[clen] = '\0';
    }

    /*
     * After ")" the fields are:
     *  3 state, 4 ppid, 5 pgrp, 6 session, 7 tty_nr, 8 tpgid, 9 flags,
     * 10 minflt, 11 cminflt, 12 majflt, 13 cmajflt, 14 utime, 15 stime,
     * 16 cutime, 17 cstime, 18 priority, 19 nice, 20 num_threads,
     * 21 itrealvalue, 22 starttime, 23 vsize, 24 rss
     */
    n = sscanf(rp + 2,
               "%c "
               "%*s %*s %*s %*s %*s %*s %*s %*s %*s %*s "  /*  4..13 */
               "%llu %llu "                                /* 14..15 */
               "%*s %*s "                                  /* 16..17 */
               "%ld %ld "                                  /* 18..19 */
               "%*s %*s "                                  /* 20..21 */
               "%llu %llu %llu",                           /* 22..24 */
               &p->state, &p->utime, &p->stime, &prio, &nice,
               &p->starttime, &p->vsize, &rss_pages);
    if (n < 8)
        return -1;

    p->priority = prio;
    p->nice = nice;
    p->rss = rss_pages * (unsigned long long)PAGESZ;

    snprintf(path, sizeof path, "/proc/%d/statm", pid);
    if (slurp(path, buf, sizeof buf) > 0) {
        unsigned long long size_pages = 0;
        if (sscanf(buf, "%llu %llu %llu", &size_pages, &res_pages, &shr_pages) == 3) {
            if (!p->vsize)
                p->vsize = size_pages * (unsigned long long)PAGESZ;
            p->rss = res_pages * (unsigned long long)PAGESZ;
            p->shr = shr_pages * (unsigned long long)PAGESZ;
        }
    }

    snprintf(path, sizeof path, "/proc/%d/status", pid);
    if (slurp(path, buf, sizeof buf) > 0) {
        char *u = strstr(buf, "\nUid:");
        if (!u)
            u = strstr(buf, "Uid:");
        if (u) {
            unsigned uid = 0;
            if (sscanf(u + 4, "%u", &uid) == 1)
                p->uid = (uid_t)uid;
        }
    }

    return 0;
}

static void compute_cpu_deltas(void)
{
    unsigned long long t, ti, pt, pti, dt, di;
    int i;

    for (i = 0; i < 8; i++)
        g_cpu_pct[i] = 0.0;

    t = cpu_total(&g_cpu_now);
    ti = g_cpu_now.idle + g_cpu_now.iowait;
    pt = cpu_total(&g_cpu_prev);
    pti = g_cpu_prev.idle + g_cpu_prev.iowait;

    dt = (t > pt) ? t - pt : 0;
    di = (ti > pti) ? ti - pti : 0;
    if (dt == 0)
        return;

    /* the eight fields are shown as percentages of the elapsed total */
    {
        const unsigned long long vals[8] = {
            g_cpu_now.user - g_cpu_prev.user,
            g_cpu_now.nice - g_cpu_prev.nice,
            g_cpu_now.system - g_cpu_prev.system,
            di,
            g_cpu_now.iowait - g_cpu_prev.iowait,
            g_cpu_now.irq - g_cpu_prev.irq,
            g_cpu_now.softirq - g_cpu_prev.softirq,
            g_cpu_now.steal - g_cpu_prev.steal,
        };
        for (i = 0; i < 8; i++)
            g_cpu_pct[i] = 100.0 * (double)vals[i] / (double)dt;
    }
}

static void read_load_uptime(void)
{
    char buf[256];
    double up = 0;

    g_load[0] = g_load[1] = g_load[2] = 0.0;
    if (slurp("/proc/loadavg", buf, sizeof buf) > 0)
        sscanf(buf, "%lf %lf %lf", &g_load[0], &g_load[1], &g_load[2]);

    if (slurp("/proc/uptime", buf, sizeof buf) > 0)
        sscanf(buf, "%lf", &up);
    g_uptime = up;
}

static void scan_procs(void)
{
    DIR *d;
    struct dirent *de;

    g_nprocs = 0;
    g_nrun = g_nsleep = g_nstop = g_nzomb = 0;

    d = opendir("/proc");
    if (!d)
        return;

    while ((de = readdir(d)) != NULL) {
        proc_t p;

        if (!is_all_digits(de->d_name))
            continue;
        if (read_one_proc(atoi(de->d_name), &p) != 0)
            continue;

        if (g_nprocs == g_capprocs) {
            size_t cap = g_capprocs ? g_capprocs * 2 : 256;
            proc_t *np = realloc(g_procs, cap * sizeof *np);
            if (!np)
                break;
            g_procs = np;
            g_capprocs = cap;
        }
        g_procs[g_nprocs++] = p;

        switch (p.state) {
        case 'R': g_nrun++; break;
        case 'T': case 't': g_nstop++; break;
        case 'Z': case 'X': g_nzomb++; break;
        default: g_nsleep++; break;
        }
    }
    closedir(d);
}

static const prev_t *find_prev(int pid, unsigned long long starttime)
{
    size_t i;

    for (i = 0; i < g_nprevs; i++)
        if (g_prevs[i].pid == pid && g_prevs[i].starttime == starttime)
            return &g_prevs[i];
    return NULL;
}

static void compute_proc_pct(unsigned long long dt)
{
    size_t i;
    double total_kb = (double)g_mem.total;

    for (i = 0; i < g_nprocs; i++) {
        proc_t *p = &g_procs[i];
        const prev_t *pv;
        unsigned long long ticks = p->utime + p->stime;

        p->pcpu = 0.0;
        if (dt > 0) {
            pv = find_prev(p->pid, p->starttime);
            if (pv != NULL && ticks >= pv->ticks) {
                unsigned long long d = ticks - pv->ticks;
                /* 100% = one core saturated, so scale by the core count */
                p->pcpu = 100.0 * (double)d * (double)NCPU / (double)dt;
            } else if (!g_have_proc_prev) {
                /* very first frame: average since boot, like top */
                p->pcpu = 100.0 * (double)ticks * (double)NCPU / (double)dt;
            }
        }

        p->pmem = total_kb > 0
                      ? 100.0 * (double)(p->rss / 1024ULL) / total_kb
                      : 0.0;
    }
}

static void save_prevs(void)
{
    size_t i;

    if (g_nprevs != g_nprocs) {
        prev_t *np = realloc(g_prevs, (g_nprocs ? g_nprocs : 1) * sizeof *np);
        if (!np)
            return;
        g_prevs = np;
    }
    for (i = 0; i < g_nprocs; i++) {
        g_prevs[i].pid = g_procs[i].pid;
        g_prevs[i].starttime = g_procs[i].starttime;
        g_prevs[i].ticks = g_procs[i].utime + g_procs[i].stime;
    }
    g_nprevs = g_nprocs;
}

/* ------------------------------------------------------------------ */
/* sorting                                                             */
/* ------------------------------------------------------------------ */

static int g_sort = 'P';   /* P cpu, M mem, T time, N pid */

static int cmp_proc(const void *a, const void *b)
{
    const proc_t *x = a, *y = b;
    int r = 0;

    switch (g_sort) {
    case 'M':
        if (x->rss != y->rss) {
            r = (x->rss < y->rss) ? 1 : -1;
            break;
        }
        /* fall through */
    case 'P':
        if (x->pcpu != y->pcpu) {
            r = (x->pcpu < y->pcpu) ? 1 : -1;
            break;
        }
        if (x->rss != y->rss)
            r = (x->rss < y->rss) ? 1 : -1;
        break;
    case 'T':
        {
            unsigned long long xt = x->utime + x->stime;
            unsigned long long yt = y->utime + y->stime;
            if (xt != yt) {
                r = (xt < yt) ? 1 : -1;
                break;
            }
        }
        break;
    case 'N':
    default:
        break;
    }

    if (r == 0)
        return x->pid - y->pid;
    return r;
}

/* ------------------------------------------------------------------ */
/* terminal handling                                                   */
/* ------------------------------------------------------------------ */

static struct termios g_orig_tio;
static int g_raw_on, g_alt_on, g_batch;
static int g_cols = 80, g_rows = 24;
static volatile sig_atomic_t g_winch, g_quit;

static void on_winch(int sig) { (void)sig; g_winch = 1; }
static void on_term(int sig)  { (void)sig; g_quit = 1; }

static void restore_term(void)
{
    if (g_raw_on) {
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &g_orig_tio);
        g_raw_on = 0;
    }
    if (g_alt_on) {
        fputs("\x1b[?1049l", stdout);
        g_alt_on = 0;
    }
    fputs("\x1b[?25h", stdout);
    fflush(stdout);
}

static void setup_term(void)
{
    struct termios t;

    if (g_batch)
        return;

    tcgetattr(STDIN_FILENO, &g_orig_tio);
    t = g_orig_tio;
    t.c_lflag &= ~(unsigned)(ICANON | ECHO);
    t.c_iflag &= ~(unsigned)(IXON | ICRNL);
    t.c_cc[VMIN] = 1;
    t.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &t);
    g_raw_on = 1;

    fputs("\x1b[?1049h\x1b[?25l", stdout);   /* alt screen, hide cursor */
    fflush(stdout);
    g_alt_on = 1;

    atexit(restore_term);
}

static void get_term_size(void)
{
    struct winsize ws;

    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0) {
        g_cols = ws.ws_col;
        g_rows = ws.ws_row;
    } else {
        g_cols = 80;
        g_rows = 24;
    }
    if (g_cols < 40)
        g_cols = 40;
    if (g_rows < 8)
        g_rows = 8;
}

#define KEY_UP    1000
#define KEY_DOWN  1001
#define KEY_LEFT  1002
#define KEY_RIGHT 1003
#define KEY_HOME  1004
#define KEY_END   1005
#define KEY_PGUP  1006
#define KEY_PGDN  1007

static int read_key(void)
{
    unsigned char c;
    struct pollfd pfd = { STDIN_FILENO, POLLIN, 0 };

    if (read(STDIN_FILENO, &c, 1) != 1)
        return -1;
    if (c != 0x1b)
        return c;

    /* escape sequence: ESC [ A/B/H/F/5~/6~ */
    if (poll(&pfd, 1, 10) <= 0)
        return 0x1b;
    if (read(STDIN_FILENO, &c, 1) != 1 || c != '[')
        return 0x1b;
    if (poll(&pfd, 1, 10) <= 0)
        return 0x1b;
    if (read(STDIN_FILENO, &c, 1) != 1)
        return 0x1b;

    switch (c) {
    case 'A': return KEY_UP;
    case 'B': return KEY_DOWN;
    case 'C': return KEY_RIGHT;
    case 'D': return KEY_LEFT;
    case 'H': return KEY_HOME;
    case 'F': return KEY_END;
    case '5':
    case '6':
        {
            unsigned char tilde;
            if (read(STDIN_FILENO, &tilde, 1) == 1 && tilde == '~')
                return c == '5' ? KEY_PGUP : KEY_PGDN;
        }
        return 0x1b;
    default:
        return 0x1b;
    }
}

/* ------------------------------------------------------------------ */
/* drawing                                                             */
/* ------------------------------------------------------------------ */

static char g_frame[1 << 18];
static size_t g_framelen;

static void fapp(const char *fmt, ...)
{
    va_list ap;
    int n;

    if (g_framelen + 1 >= sizeof g_frame)
        return;
    va_start(ap, fmt);
    n = vsnprintf(g_frame + g_framelen, sizeof g_frame - g_framelen, fmt, ap);
    va_end(ap);
    if (n > 0) {
        g_framelen += (size_t)n;
        if (g_framelen > sizeof g_frame - 1)
            g_framelen = sizeof g_frame - 1;
    }
}

static void put_line(const char *s, int highlight)
{
    size_t len = strlen(s), i;

    if (g_batch) {
        fapp("%s\n", s);
        return;
    }
    if ((int)len > g_cols)
        len = (size_t)g_cols;

    if (highlight)
        fapp("\x1b[7m");
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        fapp("%c", (c >= 32 && c < 127) ? (char)c : '?');
    }
    if (highlight) {
        int k;
        for (k = (int)len; k < g_cols; k++)
            fapp(" ");
        fapp("\x1b[0m");
    } else {
        fapp("\x1b[K");
    }
    fapp("\n");
}

static void fmt_mem(char *b, size_t n, unsigned long long bytes)
{
    double kb = (double)bytes / 1024.0;

    if (kb >= 1024.0 * 1024.0)
        snprintf(b, n, "%.1fg", kb / 1024.0 / 1024.0);
    else if (kb >= 1024.0)
        snprintf(b, n, "%.0fm", kb / 1024.0);
    else
        snprintf(b, n, "%.0fk", kb);
}

static void fmt_time_c(char *b, size_t n, unsigned long long ticks)
{
    unsigned long long cs = ticks * 100ULL / (unsigned long long)HZ;
    unsigned long long sec = cs / 100ULL;
    unsigned long long m, h;

    cs %= 100ULL;
    m = sec / 60ULL;
    sec %= 60ULL;
    h = m / 60ULL;
    m %= 60ULL;

    if (h > 0)
        snprintf(b, n, "%llu:%02llu:%02llu", h, m, sec);
    else
        snprintf(b, n, "%llu:%02llu.%02llu", m, sec, cs);
}

static void fmt_uptime(char *b, size_t n, double up)
{
    long s = (long)up;
    long days = s / 86400, h = (s % 86400) / 3600, m = (s % 3600) / 60;

    if (days > 0)
        snprintf(b, n, "%ld day%s, %2ld:%02ld", days, days == 1 ? "" : "s", h, m);
    else
        snprintf(b, n, "%2ld:%02ld", h, m);
}

static int g_sel_pid = -1;
static int g_paused;
static int g_confirm;
static char g_msg[256];
static double g_msg_time = -100.0;

static void set_msg(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_msg, sizeof g_msg, fmt, ap);
    va_end(ap);
    g_msg_time = mono();
}

static int sel_index(void)
{
    size_t i;
    for (i = 0; i < g_nprocs; i++)
        if (g_procs[i].pid == g_sel_pid)
            return (int)i;
    return -1;
}

/* read starttime (field 22) of a single process, 0 if it is gone */
static unsigned long long proc_starttime(int pid)
{
    char path[64], buf[4096];
    char *rp;
    unsigned long long st = 0;

    snprintf(path, sizeof path, "/proc/%d/stat", pid);
    if (slurp(path, buf, sizeof buf) <= 0)
        return 0;
    rp = strrchr(buf, ')');
    if (!rp)
        return 0;
    if (sscanf(rp + 2,
               "%*c %*s %*s %*s %*s %*s %*s %*s %*s %*s "
               "%*s %*s %*s %*s %*s %*s %*s %*s %*s %llu", &st) != 1)
        return 0;
    return st;
}

static void ensure_selection(void)
{
    if (g_nprocs == 0) {
        g_sel_pid = -1;
        return;
    }
    if (sel_index() < 0)
        g_sel_pid = g_procs[0].pid;
}

static void draw(void)
{
    char line[1024], tbuf[32], upbuf[64], a[16], b[16], c[16], t[40];
    struct tm tmv;
    time_t now = time(NULL);
    double buffcache;
    int nrows, i;

    g_framelen = 0;
    if (!g_batch)
        fapp("\x1b[H");

    localtime_r(&now, &tmv);
    strftime(tbuf, sizeof tbuf, "%H:%M:%S", &tmv);
    fmt_uptime(upbuf, sizeof upbuf, g_uptime);

    snprintf(line, sizeof line,
             "mtop - %s up %s,  load average: %.2f, %.2f, %.2f",
             tbuf, upbuf, g_load[0], g_load[1], g_load[2]);
    put_line(line, 0);

    snprintf(line, sizeof line,
             "Tasks: %zu total, %d running, %d sleeping, %d stopped, %d zombie",
             g_nprocs, g_nrun, g_nsleep, g_nstop, g_nzomb);
    put_line(line, 0);

    snprintf(line, sizeof line,
             "%%Cpu(s): %5.1f us, %5.1f sy, %5.1f ni, %5.1f id, "
             "%5.1f wa, %5.1f hi, %5.1f si, %5.1f st",
             g_cpu_pct[0], g_cpu_pct[2], g_cpu_pct[1], g_cpu_pct[3],
             g_cpu_pct[4], g_cpu_pct[5], g_cpu_pct[6], g_cpu_pct[7]);
    put_line(line, 0);

    buffcache = (double)(g_mem.buffers + g_mem.cached + g_mem.sreclaim) / 1024.0;
    snprintf(line, sizeof line,
             "MiB Mem : %10.1f total, %10.1f free, %10.1f used, %10.1f buff/cache",
             (double)g_mem.total / 1024.0,
             (double)g_mem.free_ / 1024.0,
             ((double)g_mem.total - (double)g_mem.avail) / 1024.0,
             buffcache);
    put_line(line, 0);

    snprintf(line, sizeof line,
             "MiB Swap: %10.1f total, %10.1f free, %10.1f used. %10.1f avail Mem",
             (double)g_mem.swap_total / 1024.0,
             (double)g_mem.swap_free / 1024.0,
             (double)(g_mem.swap_total - g_mem.swap_free) / 1024.0,
             (double)g_mem.avail / 1024.0);
    put_line(line, 0);

    put_line("", 0);

    snprintf(line, sizeof line,
             "%7s %-9s %3s %3s %8s %8s %8s %1s %5s %5s %9s %s",
             "PID", "USER", "PR", "NI", "VIRT", "RES", "SHR", "S",
             "%CPU", "%MEM", "TIME+", "COMMAND");
    put_line(line, 1);

    nrows = g_batch ? (int)g_nprocs : g_rows - 8;
    if (nrows < 0)
        nrows = 0;

    for (i = 0; i < (int)g_nprocs && i < nrows; i++) {
        proc_t *p = &g_procs[i];

        fmt_mem(a, sizeof a, p->vsize);
        fmt_mem(b, sizeof b, p->rss);
        fmt_mem(c, sizeof c, p->shr);
        fmt_time_c(t, sizeof t, p->utime + p->stime);

        snprintf(line, sizeof line,
                 "%7d %-9.9s %3ld %3ld %8s %8s %8s %c %5.1f %5.1f %9s %s",
                 p->pid, user_of(p->uid), p->priority, p->nice,
                 a, b, c, p->state, p->pcpu, p->pmem, t, p->comm);
        put_line(line, p->pid == g_sel_pid && !g_batch);
    }

    if (g_batch) {
        fapp("\n");
        return;
    }

    /* pad so the status line always sits on the last row */
    for (i = (int)g_nprocs; i < nrows; i++)
        put_line("", 0);

    /* bottom status line */
    {
        const char *sortname = "cpu";
        if (g_sort == 'M') sortname = "mem";
        else if (g_sort == 'T') sortname = "time";
        else if (g_sort == 'N') sortname = "pid";

        if (g_confirm) {
            snprintf(line, sizeof line,
                     " Send SIGTERM to %d (%s)? [y/N]",
                     g_sel_pid, sel_index() >= 0 ? g_procs[sel_index()].comm : "?");
        } else if (g_msg[0] && mono() - g_msg_time < 4.0) {
            snprintf(line, sizeof line, " %s", g_msg);
        } else if (g_paused) {
            snprintf(line, sizeof line,
                     " PAUSED | space resume | sort:%s | q quit", sortname);
        } else {
            snprintf(line, sizeof line,
                     " sort:%s | q:quit P/M/T/N:sort j/k:move x:kill "
                     "space:pause +/-:delay",
                     sortname);
        }
        put_line(line, 1);
    }

    /* drop the trailing newline so the cursor does not scroll the screen */
    if (g_framelen > 0)
        g_framelen--;
}

static void render(void)
{
    fwrite(g_frame, 1, g_framelen, stdout);
    fflush(stdout);
}

/* ------------------------------------------------------------------ */
/* data refresh                                                        */
/* ------------------------------------------------------------------ */

static void refresh_data(void)
{
    unsigned long long t, pt, dt = 0;

    read_cpustat(&g_cpu_now);
    if (!g_have_cpu_prev)
        memset(&g_cpu_prev, 0, sizeof g_cpu_prev);
    compute_cpu_deltas();          /* uses g_cpu_prev from last frame */

    t = cpu_total(&g_cpu_now);
    pt = cpu_total(&g_cpu_prev);
    if (t > pt)
        dt = t - pt;

    read_meminfo(&g_mem);
    read_load_uptime();
    scan_procs();
    compute_proc_pct(dt);
    save_prevs();

    g_cpu_prev = g_cpu_now;
    g_have_cpu_prev = 1;
    g_have_proc_prev = 1;

    qsort(g_procs, g_nprocs, sizeof *g_procs, cmp_proc);
    ensure_selection();
}

/* ------------------------------------------------------------------ */
/* key handling                                                        */
/* ------------------------------------------------------------------ */

static void move_selection(int delta)
{
    int idx = sel_index();

    if (idx < 0)
        return;
    idx += delta;
    if (idx < 0)
        idx = 0;
    if (idx >= (int)g_nprocs)
        idx = (int)g_nprocs - 1;
    g_sel_pid = g_procs[idx].pid;
}

static void handle_key(int k, double *delay)
{
    if (g_confirm) {
        int pid = g_sel_pid;
        int idx = sel_index();
        unsigned long long st = idx >= 0 ? g_procs[idx].starttime : 0;

        g_confirm = 0;
        if (k == 'y' || k == 'Y') {
            if (pid <= 0) {
                set_msg("nothing selected");
            } else if (st == 0 || proc_starttime(pid) != st) {
                set_msg("process %d is gone or was replaced, cancelled", pid);
            } else if (kill(pid, SIGTERM) == 0) {
                set_msg("SIGTERM sent to %d", pid);
            } else {
                set_msg("kill(%d) failed: %s", pid, strerror(errno));
            }
        } else {
            set_msg("kill cancelled");
        }
        return;
    }

    switch (k) {
    case 'q':
    case 'Q':
    case 3:            /* Ctrl-C */
        g_quit = 1;
        break;
    case 'P': case 'M': case 'T': case 'N':
        g_sort = k;
        qsort(g_procs, g_nprocs, sizeof *g_procs, cmp_proc);
        ensure_selection();
        break;
    case 'j': case KEY_DOWN:
        move_selection(1);
        break;
    case 'k': case KEY_UP:
        move_selection(-1);
        break;
    case KEY_PGDN:
        move_selection(10);
        break;
    case KEY_PGUP:
        move_selection(-10);
        break;
    case 'g': case KEY_HOME:
        if (g_nprocs)
            g_sel_pid = g_procs[0].pid;
        break;
    case 'G': case KEY_END:
        if (g_nprocs)
            g_sel_pid = g_procs[g_nprocs - 1].pid;
        break;
    case ' ':
        g_paused = !g_paused;
        set_msg(g_paused ? "paused" : "resumed");
        break;
    case 'x':
        if (g_sel_pid > 0)
            g_confirm = 1;
        break;
    case 'r':
        refresh_data();
        set_msg("refreshed");
        break;
    case '+': case '=':
        *delay += 0.5;
        if (*delay > 30.0)
            *delay = 30.0;
        set_msg("delay %.1fs", *delay);
        break;
    case '-': case '_':
        *delay -= 0.5;
        if (*delay < 0.5)
            *delay = 0.5;
        set_msg("delay %.1fs", *delay);
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* main                                                                */
/* ------------------------------------------------------------------ */

static void usage(FILE *out)
{
    fprintf(out,
        "usage: mtop [-b] [-d seconds] [-n iterations]\n"
        "\n"
        "  -b   batch mode, plain text (default when stdout is not a tty)\n"
        "  -d   refresh delay in seconds (default 2.0)\n"
        "  -n   stop after N frames (default: run until quit)\n"
        "  -h   this help\n"
        "  -V   version\n");
}

static void sleep_secs(double secs)
{
    struct timespec ts;

    ts.tv_sec = (time_t)secs;
    ts.tv_nsec = (long)((secs - (double)ts.tv_sec) * 1e9);
    nanosleep(&ts, NULL);
}

int main(int argc, char **argv)
{
    double delay = 2.0;
    long max_iter = -1;
    int batch = 0, opt;

    while ((opt = getopt(argc, argv, "bd:n:hV")) != -1) {
        switch (opt) {
        case 'b': batch = 1; break;
        case 'd': delay = atof(optarg); break;
        case 'n': max_iter = atol(optarg); break;
        case 'h': usage(stdout); return 0;
        case 'V': printf("mtop %s\n", VERSION); return 0;
        default: usage(stderr); return 1;
        }
    }
    if (delay < 0.1)
        delay = 0.1;
    if (!isatty(STDOUT_FILENO))
        batch = 1;
    if (batch && max_iter < 0)
        max_iter = 1;

    HZ = sysconf(_SC_CLK_TCK);
    if (HZ <= 0)
        HZ = 100;
    PAGESZ = sysconf(_SC_PAGESIZE);
    if (PAGESZ <= 0)
        PAGESZ = 4096;
    NCPU = sysconf(_SC_NPROCESSORS_ONLN);
    if (NCPU <= 0)
        NCPU = 1;

    g_batch = batch;

    if (batch) {
        long i;
        g_cols = 200;
        g_rows = 24;
        for (i = 0; i < max_iter; i++) {
            refresh_data();
            draw();
            render();
            if (i + 1 < max_iter)
                sleep_secs(delay);
        }
        return 0;
    }

    {
        struct sigaction sa;

        memset(&sa, 0, sizeof sa);
        sa.sa_handler = on_winch;
        sigaction(SIGWINCH, &sa, NULL);
        sa.sa_handler = on_term;
        sigaction(SIGINT, &sa, NULL);
        sigaction(SIGTERM, &sa, NULL);
        setup_term();
        get_term_size();
    }

    refresh_data();

    {
        double next_refresh = mono() + delay;
        int dirty = 1;

        while (!g_quit) {
            struct pollfd pfd = { STDIN_FILENO, POLLIN, 0 };
            double now, wait;
            int timeout, pr;

            wait = next_refresh - mono();
            timeout = (int)(wait * 1000.0);
            if (timeout < 0)
                timeout = 0;
            if (g_paused && timeout > 200)
                timeout = 200;

            pr = poll(&pfd, 1, timeout);
            if (pr > 0) {
                int key = read_key();
                if (key < 0) {
                    g_quit = 1;
                    break;
                }
                handle_key(key, &delay);
                dirty = 1;
            }
            if (g_winch) {
                g_winch = 0;
                get_term_size();
                dirty = 1;
            }

            now = mono();
            if (!g_paused && now >= next_refresh) {
                refresh_data();
                next_refresh = now + delay;
                dirty = 1;
            }

            if (dirty) {
                ensure_selection();
                draw();
                render();
                dirty = 0;
            }
        }
    }

    restore_term();
    return 0;
}
