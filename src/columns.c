/*
 * columns.c - column descriptors, the active list and sorting.
 */
#include "columns.h"

#include <stdio.h>
#include <string.h>

#include "config.h"
#include "format.h"
#include "theme.h"
#include "util.h"
#include "view.h"
#include "procinfo.h"
#include <limits.h>

/* ------------------------------------------------------------------ */
/* formatters                                                          */
/* ------------------------------------------------------------------ */

static int f_pid(const proc_t *p, char *b, size_t n)
{
    snprintf(b, n, "%d", p->pid);
    return ROLE_DEFAULT;
}

static int f_user(const proc_t *p, char *b, size_t n)
{
    snprintf(b, n, "%s", user_of(p->uid));
    return p->uid == 0 ? ROLE_DIM : ROLE_DEFAULT;
}

static int f_pri(const proc_t *p, char *b, size_t n)
{
    snprintf(b, n, "%ld", p->priority);
    return ROLE_DEFAULT;
}

static int f_ni(const proc_t *p, char *b, size_t n)
{
    snprintf(b, n, "%ld", p->nice);
    if (p->nice < 0)
        return ROLE_STATE_BAD;
    return p->nice > 0 ? ROLE_DIM : ROLE_DEFAULT;
}

static int mem_role(unsigned long long bytes)
{
    if (bytes >= 1024ULL * 1024ULL * 1024ULL)
        return ROLE_CPU_HIGH;
    if (bytes >= 100ULL * 1024ULL * 1024ULL)
        return ROLE_CPU_MID;
    return ROLE_DEFAULT;
}

static int f_virt(const proc_t *p, char *b, size_t n)
{
    fmt_mem(b, n, p->vsize);
    return p->vsize == 0 ? ROLE_DIM : ROLE_DEFAULT;
}

static int f_res(const proc_t *p, char *b, size_t n)
{
    fmt_mem(b, n, p->rss);
    return p->rss == 0 ? ROLE_DIM : mem_role(p->rss);
}

static int f_shr(const proc_t *p, char *b, size_t n)
{
    fmt_mem(b, n, p->shr);
    return p->shr == 0 ? ROLE_DIM : ROLE_DEFAULT;
}

static int f_state(const proc_t *p, char *b, size_t n)
{
    snprintf(b, n, "%c", p->state ? p->state : '?');
    switch (p->state) {
    case 'R': return ROLE_STATE_RUN;
    case 'D': case 'Z': return ROLE_STATE_BAD;
    case 'T': case 't': return ROLE_STATE_STOP;
    default: return ROLE_DIM;
    }
}

static int f_cpu(const proc_t *p, char *b, size_t n)
{
    snprintf(b, n, "%.1f", p->pcpu);
    if (p->pcpu < 0.05)
        return ROLE_DIM;
    return p->pcpu >= 25.0 ? theme_level_role(p->pcpu) : ROLE_DEFAULT;
}

static int f_mem(const proc_t *p, char *b, size_t n)
{
    snprintf(b, n, "%.1f", p->pmem);
    if (p->pmem < 0.05)
        return ROLE_DIM;
    return p->pmem >= 10.0 ? theme_level_role(p->pmem * 2.5) : ROLE_DEFAULT;
}

static int f_time(const proc_t *p, char *b, size_t n)
{
    fmt_time_ticks(b, n, p->utime + p->stime);
    return ROLE_DEFAULT;
}

static int f_thr(const proc_t *p, char *b, size_t n)
{
    snprintf(b, n, "%d", p->nthreads);
    return p->nthreads <= 1 ? ROLE_DIM : ROLE_DEFAULT;
}

/*
 * The command text. In thread mode the command line belongs to the whole
 * process, so only its main thread (pid == tgid) shows it; every other
 * thread shows its own name (comm), as htop does.
 */
static const char *command_text(const proc_t *p, char *b, size_t n)
{
    if (view_cmdline() && p->tgid > 0 && p->tgid != p->pid)
        return p->comm;
    return view_command(p, b, n);
}

static int f_command(const proc_t *p, char *b, size_t n)
{
    const char *t = command_text(p, b, n);

    if (t != b)
        snprintf(b, n, "%s", t);
    /* kernel threads have no memory map */
    if ((p->flags & PROC_F_KTHREAD) || (p->vsize == 0 && p->state != 'Z'))
        return ROLE_DIM;
    return ROLE_DEFAULT;
}

static int f_tgid(const proc_t *p, char *b, size_t n)
{
    snprintf(b, n, "%d", p->tgid);
    return ROLE_DEFAULT;
}
static int f_fds(const proc_t *p, char *b, size_t n)
{
    if (p->nfds < 0)
        snprintf(b, n, "-");
    else
        snprintf(b, n, "%d", p->nfds);
    return ROLE_DEFAULT;
}
static int f_pss(const proc_t *p, char *b, size_t n)
{
    if (p->pss == ULLONG_MAX)
        snprintf(b, n, "-");
    else
        fmt_mem(b, n, p->pss);
    return ROLE_DEFAULT;
}
static int f_swap(const proc_t *p, char *b, size_t n)
{
    if (p->swap == ULLONG_MAX)
        snprintf(b, n, "-");
    else
        fmt_mem(b, n, p->swap);
    return ROLE_DEFAULT;
}
static int f_gpu(const proc_t *p, char *b, size_t n)
{
    if (!(p->gpu >= 0.0)) {
        snprintf(b, n, "-");
        return ROLE_DIM;
    }
    snprintf(b, n, "%.1f", p->gpu);
    if (p->gpu < 0.05)
        return ROLE_DIM;
    return p->gpu >= 25.0 ? theme_level_role(p->gpu) : ROLE_DEFAULT;
}

static int f_gpu_mem(const proc_t *p, char *b, size_t n)
{
    if (p->gpu_mem == ULLONG_MAX) {
        snprintf(b, n, "-");
        return ROLE_DIM;
    }
    fmt_mem(b, n, p->gpu_mem);
    return p->gpu_mem == 0 ? ROLE_DIM : mem_role(p->gpu_mem);
}

static int f_io_r(const proc_t *p, char *b, size_t n)
{
    if (p->io_rrate < 0)
        snprintf(b, n, "-");
    else
        fmt_mem(b, n, (unsigned long long)p->io_rrate);
    return ROLE_DEFAULT;
}
static int f_io_w(const proc_t *p, char *b, size_t n)
{
    if (p->io_wrate < 0)
        snprintf(b, n, "-");
    else
        fmt_mem(b, n, (unsigned long long)p->io_wrate);
    return ROLE_DEFAULT;
}
static int f_net_rx(const proc_t *p, char *b, size_t n)
{
    if (!(p->net_rx >= 0.0))
        snprintf(b, n, "-");
    else
        fmt_mem(b, n, (unsigned long long)p->net_rx);
    return ROLE_DEFAULT;
}
static int f_net_tx(const proc_t *p, char *b, size_t n)
{
    if (!(p->net_tx >= 0.0))
        snprintf(b, n, "-");
    else
        fmt_mem(b, n, (unsigned long long)p->net_tx);
    return ROLE_DEFAULT;
}
static int f_cgroup(const proc_t *p, char *b, size_t n)
{
    const char *s = cgroup_get(p->pid, p->starttime);
    snprintf(b, n, "%s", *s ? s : "-");
    return ROLE_DEFAULT;
}

/* ------------------------------------------------------------------ */
/* comparators (ascending; snapshot_sort_by breaks ties by pid)        */
/* ------------------------------------------------------------------ */

#define CMP(a, b) ((a) < (b) ? -1 : (a) > (b) ? 1 : 0)

static int c_pid(const proc_t *a, const proc_t *b) { return CMP(a->pid, b->pid); }
static int c_pri(const proc_t *a, const proc_t *b) { return CMP(a->priority, b->priority); }
static int c_ni(const proc_t *a, const proc_t *b) { return CMP(a->nice, b->nice); }
static int c_virt(const proc_t *a, const proc_t *b) { return CMP(a->vsize, b->vsize); }
static int c_shr(const proc_t *a, const proc_t *b) { return CMP(a->shr, b->shr); }
static int c_state(const proc_t *a, const proc_t *b) { return CMP(a->state, b->state); }

static int c_tgid(const proc_t *a, const proc_t *b)
{
    return CMP(a->tgid, b->tgid);
}
static int c_fds(const proc_t *a, const proc_t *b)
{
    return CMP(a->nfds, b->nfds);
}
static int c_pss(const proc_t *a, const proc_t *b)
{
    return CMP(a->pss == ULLONG_MAX ? 0 : a->pss + 1, b->pss == ULLONG_MAX ? 0 : b->pss + 1);
}
static int c_swap(const proc_t *a, const proc_t *b)
{
    return CMP(a->swap == ULLONG_MAX ? 0 : a->swap + 1, b->swap == ULLONG_MAX ? 0 : b->swap + 1);
}
static int c_gpu(const proc_t *a, const proc_t *b)
{
    return CMP(a->gpu, b->gpu);
}
static int c_gpu_mem(const proc_t *a, const proc_t *b)
{
    return CMP(a->gpu_mem == ULLONG_MAX ? 0 : a->gpu_mem + 1,
               b->gpu_mem == ULLONG_MAX ? 0 : b->gpu_mem + 1);
}
static int c_io_r(const proc_t *a, const proc_t *b)
{
    return CMP(a->io_rrate, b->io_rrate);
}
static int c_io_w(const proc_t *a, const proc_t *b)
{
    return CMP(a->io_wrate, b->io_wrate);
}
static int c_net_rx(const proc_t *a, const proc_t *b)
{
    return CMP(a->net_rx, b->net_rx);
}
static int c_net_tx(const proc_t *a, const proc_t *b)
{
    return CMP(a->net_tx, b->net_tx);
}
static int c_cgroup(const proc_t *a, const proc_t *b)
{
    return strcmp(cgroup_get(a->pid, a->starttime), cgroup_get(b->pid, b->starttime));
}

static int c_user(const proc_t *a, const proc_t *b)
{
    if (a->uid == b->uid)
        return 0;
    return strcmp(user_of(a->uid), user_of(b->uid));
}

/* Same tie-breaks as the old 'P' and 'M' keys. */
static int c_cpu(const proc_t *a, const proc_t *b)
{
    int r = CMP(a->pcpu, b->pcpu);
    return r ? r : CMP(a->rss, b->rss);
}

static int c_res(const proc_t *a, const proc_t *b)
{
    int r = CMP(a->rss, b->rss);
    return r ? r : CMP(a->pcpu, b->pcpu);
}

static int c_time(const proc_t *a, const proc_t *b)
{
    return CMP(a->utime + a->stime, b->utime + b->stime);
}

static int c_thr(const proc_t *a, const proc_t *b)
{
    return CMP(a->nthreads, b->nthreads);
}

static int c_command(const proc_t *a, const proc_t *b)
{
    return strcmp(a->comm, b->comm);
}

/* ------------------------------------------------------------------ */
/* table                                                               */
/* ------------------------------------------------------------------ */

static const column_t TABLE[] = {
    /* id       title      w  align         prio need           desc */
    {"pid", "PID", 7, ALIGN_RIGHT, 1, 0, 0, f_pid, c_pid},
    {"user", "USER", 9, ALIGN_LEFT, 4, 0, 0, f_user, c_user},
    {"pri", "PR", 3, ALIGN_RIGHT, 11, 0, 1, f_pri, c_pri},
    {"ni", "NI", 3, ALIGN_RIGHT, 10, 0, 1, f_ni, c_ni},
    {"virt", "VIRT", 8, ALIGN_RIGHT, 8, 0, 1, f_virt, c_virt},
    {"res", "RES", 8, ALIGN_RIGHT, 5, 0, 1, f_res, c_res},
    {"shr", "SHR", 8, ALIGN_RIGHT, 9, PROC_NEED_SHR, 1, f_shr, c_shr},
    {"state", "S", 1, ALIGN_LEFT, 6, 0, 0, f_state, c_state},
    {"cpu", "%CPU", 5, ALIGN_RIGHT, 2, 0, 1, f_cpu, c_cpu},
    {"mem", "%MEM", 5, ALIGN_RIGHT, 3, 0, 1, f_mem, c_res},
    {"time", "TIME+", 9, ALIGN_RIGHT, 7, 0, 1, f_time, c_time},
    {"command", "COMMAND", 0, ALIGN_LEFT, 0, 0, 0, f_command, c_command},
    {"threads", "THR", 4, ALIGN_RIGHT, 12, 0, 1, f_thr, c_thr},
    {"tgid", "TGID", 7, ALIGN_RIGHT, 13, 0, 0, f_tgid, c_tgid},
    {"io_r", "IO_R/s", 8, ALIGN_RIGHT, 14, PROC_NEED_IO, 1, f_io_r, c_io_r},
    {"io_w", "IO_W/s", 8, ALIGN_RIGHT, 15, PROC_NEED_IO, 1, f_io_w, c_io_w},
    {"fds", "FDS", 5, ALIGN_RIGHT, 16, PROC_NEED_FDS, 1, f_fds, c_fds},
    {"pss", "PSS", 8, ALIGN_RIGHT, 17, PROC_NEED_SMAPS, 1, f_pss, c_pss},
    {"swap", "SWAP", 8, ALIGN_RIGHT, 18, PROC_NEED_SMAPS, 1, f_swap, c_swap},
    {"gpu", "%GPU", 5, ALIGN_RIGHT, 20, PROC_NEED_GPU, 1, f_gpu, c_gpu},
    {"gpu_mem", "GPUMEM", 8, ALIGN_RIGHT, 21, PROC_NEED_GPU, 1, f_gpu_mem, c_gpu_mem},
    {"cgroup", "CGROUP", 20, ALIGN_LEFT, 19, PROC_NEED_CGROUP, 0, f_cgroup, c_cgroup},
    {"net_rx", "RX/s", 8, ALIGN_RIGHT, 20, PROC_NEED_NET, 1, f_net_rx, c_net_rx},
    {"net_tx", "TX/s", 8, ALIGN_RIGHT, 21, PROC_NEED_NET, 1, f_net_tx, c_net_tx},
};
#define NTABLE ((int)(sizeof TABLE / sizeof TABLE[0]))

static const char DEFAULT_COLUMNS[] =
    "pid user pri ni virt res state cpu mem time command";

static int g_active[COL_MAX];
static int g_nactive;
static int g_sort = 8;          /* TABLE index: cpu */
static int g_desc = 1;

static int find(const char *id, size_t len)
{
    int i;

    for (i = 0; i < NTABLE; i++)
        if (strlen(TABLE[i].id) == len && strncmp(TABLE[i].id, id, len) == 0)
            return i;
    return -1;
}

const char *columns_known(void)
{
    return "pid user pri ni virt res shr state cpu mem time threads tgid io_r io_w fds pss swap "
           "gpu gpu_mem cgroup net_rx net_tx command";
}

int columns_configure(const char *spec, char *err, size_t errcap)
{
    const char *p;
    int n = 0;

    if (!spec || !*spec)
        spec = DEFAULT_COLUMNS;
    p = spec;
    while (*p) {
        const char *s;
        int idx, k;

        while (*p == ' ' || *p == ',' || *p == '\t')
            p++;
        if (!*p)
            break;
        s = p;
        while (*p && *p != ' ' && *p != ',' && *p != '\t')
            p++;
        idx = find(s, (size_t)(p - s));
        if (idx < 0) {
            snprintf(err, errcap, "unknown column '%.*s' (known: %s)",
                     (int)(p - s), s, columns_known());
            return -1;
        }
        for (k = 0; k < n; k++)
            if (g_active[k] == idx) {
                snprintf(err, errcap, "column '%s' listed twice", TABLE[idx].id);
                return -1;
            }
        if (n == COL_MAX) {
            snprintf(err, errcap, "too many columns");
            return -1;
        }
        g_active[n++] = idx;
    }
    if (n == 0) {
        snprintf(err, errcap, "no columns given");
        return -1;
    }
    g_nactive = n;
    return 0;
}

int columns_set_sort(const char *id, int desc, char *err, size_t errcap)
{
    int idx = (id && *id) ? find(id, strlen(id)) : find("cpu", 3);

    if (idx < 0) {
        snprintf(err, errcap, "unknown sort column '%s' (known: %s)",
                 id, columns_known());
        return -1;
    }
    g_sort = idx;
    g_desc = desc == CONFIG_AUTO ? TABLE[idx].desc : desc != 0;
    return 0;
}

int columns_count(void)
{
    return g_nactive;
}

const column_t *columns_get(int i)
{
    return &TABLE[g_active[i]];
}

unsigned columns_need_all(void)
{
    unsigned need = 0;
    int i;

    for (i = 0; i < g_nactive; i++)
        need |= TABLE[g_active[i]].need;
    return need;
}

int columns_fit(int width, int *vis, int maxvis, unsigned *need)
{
    int on[COL_MAX];
    int i, total, nvis = 0;

    for (i = 0; i < g_nactive; i++)
        on[i] = 1;

    for (;;) {
        int worst = -1;

        total = -1;                 /* no space before the first column */
        for (i = 0; i < g_nactive; i++) {
            const column_t *c = &TABLE[g_active[i]];

            if (!on[i])
                continue;
            total += 1 + (c->width ? c->width : COL_FLEX_MIN);
            if (c->priority > 0 &&
                (worst < 0 || c->priority > TABLE[g_active[worst]].priority))
                worst = i;
        }
        if (total <= width || worst < 0)
            break;
        on[worst] = 0;
    }

    *need = 0;
    for (i = 0; i < g_nactive && nvis < maxvis; i++)
        if (on[i]) {
            vis[nvis++] = i;
            *need |= TABLE[g_active[i]].need;
        }
    return nvis;
}

/* ------------------------------------------------------------------ */
/* sorting                                                             */
/* ------------------------------------------------------------------ */

const column_t *columns_sort_col(void)
{
    return &TABLE[g_sort];
}

int columns_sort_desc(void)
{
    return g_desc;
}

void columns_sort_toggle(void)
{
    g_desc = !g_desc;
}

void columns_sort_step(int delta)
{
    int i, pos = -1;

    if (g_nactive == 0)
        return;
    for (i = 0; i < g_nactive; i++)
        if (g_active[i] == g_sort)
            pos = i;
    if (pos < 0)
        pos = delta > 0 ? -1 : 0;
    pos = (pos + delta + g_nactive) % g_nactive;
    g_sort = g_active[pos];
    g_desc = TABLE[g_sort].desc;
}

int columns_sort_by_id(const char *id)
{
    int idx = find(id, strlen(id));

    if (idx < 0)
        return -1;
    g_sort = idx;
    g_desc = TABLE[idx].desc;
    return 0;
}

void columns_apply_sort(snapshot_t *s)
{
    snapshot_sort_by(s, TABLE[g_sort].compare, g_desc);
}

int column_cell(const column_t *c, const proc_t *p, char *buf, size_t n)
{
    return c->format(p, buf, n);
}

/*
 * Raw values for the CSV output: the same data as the column formatter,
 * but without padding or (kB/MB) units, and an empty field when the value
 * is unknown instead of a made-up zero.
 */
int column_raw_value(const column_t *c, const proc_t *p, char *buf, size_t n)
{
    const char *id = c->id;

    if (buf && n)
        buf[0] = '\0';
    if (!id || !p)
        return 0;

    if (strcmp(id, "pid") == 0) {
        snprintf(buf, n, "%d", p->pid);
        return 1;
    }
    if (strcmp(id, "tgid") == 0) {
        snprintf(buf, n, "%d", p->tgid);
        return 1;
    }
    if (strcmp(id, "user") == 0) {
        snprintf(buf, n, "%s", user_of(p->uid));
        return 1;
    }
    if (strcmp(id, "pri") == 0) {
        snprintf(buf, n, "%ld", p->priority);
        return 1;
    }
    if (strcmp(id, "ni") == 0) {
        snprintf(buf, n, "%ld", p->nice);
        return 1;
    }
    if (strcmp(id, "virt") == 0) {
        snprintf(buf, n, "%llu", p->vsize);
        return 1;
    }
    if (strcmp(id, "res") == 0) {
        snprintf(buf, n, "%llu", p->rss);
        return 1;
    }
    if (strcmp(id, "shr") == 0) {
        snprintf(buf, n, "%llu", p->shr);
        return 1;
    }
    if (strcmp(id, "state") == 0) {
        snprintf(buf, n, "%c", p->state ? p->state : '?');
        return 1;
    }
    if (strcmp(id, "cpu") == 0) {
        snprintf(buf, n, "%.1f", p->pcpu);
        return 1;
    }
    if (strcmp(id, "mem") == 0) {
        snprintf(buf, n, "%.1f", p->pmem);
        return 1;
    }
    if (strcmp(id, "time") == 0) {
        long hz = sysconst()->hz;

        snprintf(buf, n, "%.2f",
                 hz > 0 ? (double)(p->utime + p->stime) / (double)hz : 0.0);
        return 1;
    }
    if (strcmp(id, "threads") == 0) {
        snprintf(buf, n, "%d", p->nthreads);
        return 1;
    }
    if (strcmp(id, "fds") == 0) {
        if (p->nfds < 0)
            return 0;
        snprintf(buf, n, "%d", p->nfds);
        return 1;
    }
    if (strcmp(id, "pss") == 0) {
        if (p->pss == ULLONG_MAX)
            return 0;
        snprintf(buf, n, "%llu", p->pss);
        return 1;
    }
    if (strcmp(id, "swap") == 0) {
        if (p->swap == ULLONG_MAX)
            return 0;
        snprintf(buf, n, "%llu", p->swap);
        return 1;
    }
    if (strcmp(id, "gpu") == 0) {
        if (!(p->gpu >= 0.0))
            return 0;
        snprintf(buf, n, "%.1f", p->gpu);
        return 1;
    }
    if (strcmp(id, "gpu_mem") == 0) {
        if (p->gpu_mem == ULLONG_MAX)
            return 0;
        snprintf(buf, n, "%llu", p->gpu_mem);
        return 1;
    }
    if (strcmp(id, "io_r") == 0) {
        if (!(p->io_rrate >= 0.0))
            return 0;
        snprintf(buf, n, "%.1f", p->io_rrate);
        return 1;
    }
    if (strcmp(id, "io_w") == 0) {
        if (!(p->io_wrate >= 0.0))
            return 0;
        snprintf(buf, n, "%.1f", p->io_wrate);
        return 1;
    }
    if (strcmp(id, "net_rx") == 0) {
        if (!(p->net_rx >= 0.0))
            return 0;
        snprintf(buf, n, "%.1f", p->net_rx);
        return 1;
    }
    if (strcmp(id, "net_tx") == 0) {
        if (!(p->net_tx >= 0.0))
            return 0;
        snprintf(buf, n, "%.1f", p->net_tx);
        return 1;
    }
    if (strcmp(id, "command") == 0) {
        const char *t = command_text(p, buf, n);

        if (t != buf)
            snprintf(buf, n, "%s", t);
        return 1;
    }
    if (strcmp(id, "cgroup") == 0) {
        const char *cg = cgroup_get(p->pid, p->starttime);

        if (!cg || !*cg)
            return 0;
        snprintf(buf, n, "%s", cg);
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* phase 7: the setup screen                                           */
/* ------------------------------------------------------------------ */

int columns_table_count(void)
{
    return NTABLE;
}

const column_t *columns_table_get(int i)
{
    return i >= 0 && i < NTABLE ? &TABLE[i] : NULL;
}

int columns_active_pos(const column_t *c)
{
    int i;

    for (i = 0; i < g_nactive; i++)
        if (&TABLE[g_active[i]] == c)
            return i;
    return -1;
}

const char *columns_spec(char *buf, size_t n)
{
    size_t len = 0;
    int i;

    if (n)
        buf[0] = '\0';
    for (i = 0; i < g_nactive && len < n; i++)
        len += (size_t)snprintf(buf + len, n - len, "%s%s", i ? " " : "",
                                TABLE[g_active[i]].id);
    return buf;
}

int columns_is_default(void)
{
    char t[256];

    return strcmp(columns_spec(t, sizeof t), DEFAULT_COLUMNS) == 0;
}
