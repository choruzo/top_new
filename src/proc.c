/*
 * proc.c - per-process collection from /proc and the sorting rules.
 */
#define _GNU_SOURCE

#include "proc.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "util.h"
#include "procdata.h"
#include <limits.h>

/* Layout of the records returned by getdents64(2). */
struct mtop_dirent64 {
    unsigned long long d_ino;
    long long d_off;
    unsigned short d_reclen;
    unsigned char d_type;
    char d_name[];
};

void proc_list_init(proc_list_t *l)
{
    l->items = NULL;
    l->n = 0;
    l->cap = 0;
}

void proc_list_free(proc_list_t *l)
{
    free(l->items);
    proc_list_init(l);
}

void proc_state_init(proc_state_t *st)
{
    st->items = NULL;
    st->n = 0;
    st->have_prev = 0;
}

void proc_state_free(proc_state_t *st)
{
    free(st->items);
    proc_state_init(st);
}

/* ------------------------------------------------------------------ */
/* /proc/<pid>/stat parsing                                            */
/* ------------------------------------------------------------------ */

static const char *skip_blanks(const char *s)
{
    while (*s == ' ')
        s++;
    return s;
}

static const char *parse_ull(const char *s, unsigned long long *out)
{
    unsigned long long v = 0;

    s = skip_blanks(s);
    if (*s < '0' || *s > '9')
        return NULL;
    do {
        v = v * 10 + (unsigned)(*s - '0');
        s++;
    } while (*s >= '0' && *s <= '9');
    *out = v;
    return s;
}

static const char *parse_long(const char *s, long *out)
{
    int neg = 0;
    const char *p;
    unsigned long long v;

    s = skip_blanks(s);
    if (*s == '-' || *s == '+') {
        neg = (*s == '-');
        s++;
    }
    p = parse_ull(s, &v);
    if (!p)
        return NULL;
    *out = neg ? -(long)v : (long)v;
    return p;
}

/* Move past n whitespace-separated fields. */
static const char *skip_fields(const char *s, int n)
{
    while (n-- > 0) {
        s = skip_blanks(s);
        while (*s != '\0' && *s != ' ' && *s != '\n')
            s++;
    }
    return s;
}

/* PF_KTHREAD in field 9 (flags) of /proc/<pid>/stat. */
#define STAT_PF_KTHREAD 0x00200000ULL

/*
 * Parse fields 3 (state) to 24 (rss) of /proc/<pid>/stat. The comm may contain
 * spaces and parentheses, so everything starts after the *last* ')'.
 */
int proc_parse_stat_line(const char *buf, proc_t *p,
                         unsigned long long *rss_pages)
{
    const char *lp = strchr(buf, '(');
    const char *rp = strrchr(buf, ')');
    const char *s;
    long prio = 0, nice = 0, nthreads = 0;
    unsigned long long v;

    if (!lp || !rp || rp < lp)
        return -1;
    /* Field 3 starts after ") "; a line ending at ')' would read past NUL. */
    if (rp[1] != ' ')
        return -1;
    {
        size_t clen = (size_t)(rp - lp - 1);
        if (clen >= sizeof p->comm)
            clen = sizeof p->comm - 1;
        memcpy(p->comm, lp + 1, clen);
        p->comm[clen] = '\0';
    }

    s = rp + 2;                         /* field 3: state */
    if (*s == '\0' || *s == ' ')
        return -1;
    p->state = *s;
    s++;

    /* Fields 4 (ppid) and 9 (flags) come from the same line, no extra read. */
    if (!(s = parse_ull(s, &v)))        /* 4 */
        return -1;
    p->ppid = (int)v;
    s = skip_fields(s, 4);              /* 5..8 */
    if (!(s = parse_ull(s, &v)))        /* 9 */
        return -1;
    p->flags = (v & STAT_PF_KTHREAD) ? PROC_F_KTHREAD : 0;
    s = skip_fields(s, 4);              /* 10..13 */
    if (!(s = parse_ull(s, &p->utime))) /* 14 */
        return -1;
    if (!(s = parse_ull(s, &p->stime))) /* 15 */
        return -1;
    s = skip_fields(s, 2);              /* 16..17 */
    if (!(s = parse_long(s, &prio)))    /* 18 */
        return -1;
    if (!(s = parse_long(s, &nice)))    /* 19 */
        return -1;
    if (!(s = parse_long(s, &nthreads))) /* 20 */
        return -1;
    s = skip_fields(s, 1);              /* 21 */
    if (!(s = parse_ull(s, &p->starttime)))  /* 22 */
        return -1;
    if (!(s = parse_ull(s, &p->vsize)))      /* 23 */
        return -1;
    if (!(s = parse_ull(s, &v)))             /* 24 */
        return -1;

    p->priority = prio;
    p->nice = nice;
    p->nthreads = (int)nthreads;
    *rss_pages = v;
    return 0;
}

int proc_parse_statm_line(const char *buf, unsigned long long *size,
                          unsigned long long *res, unsigned long long *shr)
{
    const char *s = buf;

    if (!(s = parse_ull(s, size)))
        return -1;
    if (!(s = parse_ull(s, res)))
        return -1;
    if (!(s = parse_ull(s, shr)))
        return -1;
    return 0;
}

/* Format pid into buf without snprintf; returns the number of digits. */
static size_t fmt_pid(char *buf, int pid)
{
    char tmp[12];
    size_t n = 0, i;
    unsigned v = (unsigned)pid;

    do {
        tmp[n++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    for (i = 0; i < n; i++)
        buf[i] = tmp[n - 1 - i];
    buf[n] = '\0';
    return n;
}

/*
 * Processes listed in /proc whose stat/statm/status could not be read for
 * permission reasons during the current scan (hidepid, container). The
 * counter is per scan and copied into snapshot_t.ndenied.
 */
static int g_scanning;
static int g_scan_denied;

int proc_scan_denied(void)
{
    return g_scan_denied;
}

static int permission_error(void)
{
    return errno == EACCES || errno == EPERM;
}

/* ------------------------------------------------------------------ */
/* per-process GPU clients (PROC_NEED_GPU)                             */
/* ------------------------------------------------------------------ */

#define GPU_FDINFO_MAX 16384
#define GPU_MAX_CLIENTS 8

static unsigned long long gpu_key(unsigned long long client, const char *name)
{
    unsigned long long h = 1469598103934665603ULL;

    while (*name) {
        h ^= (unsigned char)*name++;
        h *= 1099511628211ULL;
    }
    h ^= client;
    h *= 1099511628211ULL;
    return h;
}

static int gpu_number(const char *s, unsigned long long *out)
{
    char *end;

    while (*s == ' ' || *s == '\t')
        s++;
    errno = 0;
    *out = strtoull(s, &end, 10);
    return end == s || errno == ERANGE ? -1 : 0;
}

/* fdinfo memory counters carry a unit ("KiB" in current kernels). */
static int gpu_memory(const char *s, unsigned long long *out)
{
    char *end;
    unsigned long long v;

    while (*s == ' ' || *s == '\t')
        s++;
    errno = 0;
    v = strtoull(s, &end, 10);
    if (end == s || errno == ERANGE)
        return -1;
    while (*end == ' ' || *end == '\t')
        end++;
    if (strncmp(end, "KiB", 3) == 0)
        v *= 1024ULL;
    else if (strncmp(end, "MiB", 3) == 0)
        v *= 1024ULL * 1024ULL;
    else if (strncmp(end, "GiB", 3) == 0)
        v *= 1024ULL * 1024ULL * 1024ULL;
    else if (strncmp(end, "kB", 2) == 0 || strncmp(end, "MB", 2) == 0)
        v *= 1000ULL;
    else if (strncmp(end, "GB", 2) == 0)
        v *= 1000ULL * 1000ULL * 1000ULL;
    *out = v;
    return 0;
}

static gpu_eng_t *gpu_engine(proc_t *p, unsigned long long key)
{
    int i;

    for (i = 0; i < p->gpu_neng; i++)
        if (p->gpu_eng[i].key == key)
            return &p->gpu_eng[i];
    if (p->gpu_neng >= PROC_GPU_MAX_ENG)
        return NULL;
    memset(&p->gpu_eng[p->gpu_neng], 0, sizeof p->gpu_eng[0]);
    p->gpu_eng[p->gpu_neng].key = key;
    p->gpu_eng[p->gpu_neng].capacity = 1;
    return &p->gpu_eng[p->gpu_neng++];
}

/* Engine name of a "drm-<prefix><name>: value" line, or NULL. */
static const char *gpu_line_name(const char *line, const char *prefix,
                                 char *name, size_t cap)
{
    const char *s = line + strlen(prefix);
    const char *colon = strchr(s, ':');
    size_t n;

    if (!colon)
        return NULL;
    n = (size_t)(colon - s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t'))
        n--;
    if (n == 0 || n >= cap)
        return NULL;
    memcpy(name, s, n);
    name[n] = '\0';
    return colon + 1;
}

/*
 * Parse one DRM fdinfo file. Engines are appended to p; the memory is
 * returned separately so the caller can decide between the resident and
 * the total (drm-memory-*) region lines.
 */
static void gpu_parse_fdinfo(proc_t *p, unsigned long long client, char *buf,
                             unsigned long long *mem_res,
                             unsigned long long *mem_tot,
                             int *have_res, int *have_tot)
{
    char *line, *save = NULL;

    for (line = strtok_r(buf, "\n", &save); line;
         line = strtok_r(NULL, "\n", &save)) {
        char name[48];
        const char *val;
        unsigned long long v;
        gpu_eng_t *e;

        if (strncmp(line, "drm-engine-capacity-", 20) == 0) {
            val = gpu_line_name(line, "drm-engine-capacity-", name,
                                sizeof name);
            if (val && gpu_number(val, &v) == 0) {
                e = gpu_engine(p, gpu_key(client, name));
                if (e)
                    e->capacity = v ? (unsigned)v : 1;
            }
        } else if (strncmp(line, "drm-engine-", 11) == 0) {
            val = gpu_line_name(line, "drm-engine-", name, sizeof name);
            if (val && gpu_number(val, &v) == 0) {
                e = gpu_engine(p, gpu_key(client, name));
                if (e) {
                    e->ns = v;
                    e->have_ns = 1;
                }
            }
        } else if (strncmp(line, "drm-cycles-", 11) == 0) {
            val = gpu_line_name(line, "drm-cycles-", name, sizeof name);
            if (val && gpu_number(val, &v) == 0) {
                e = gpu_engine(p, gpu_key(client, name));
                if (e) {
                    e->cycles = v;
                    e->have_cycles = 1;
                }
            }
        } else if (strncmp(line, "drm-total-cycles-", 17) == 0) {
            val = gpu_line_name(line, "drm-total-cycles-", name, sizeof name);
            if (val && gpu_number(val, &v) == 0) {
                e = gpu_engine(p, gpu_key(client, name));
                if (e) {
                    e->total = v;
                    e->have_total = 1;
                }
            }
        } else if (strncmp(line, "drm-resident-", 13) == 0) {
            val = strchr(line + 13, ':');
            if (val && gpu_memory(val + 1, &v) == 0) {
                *mem_res += v;
                *have_res = 1;
            }
        } else if (strncmp(line, "drm-memory-", 11) == 0) {
            val = strchr(line + 11, ':');
            if (val && gpu_memory(val + 1, &v) == 0) {
                *mem_tot += v;
                *have_tot = 1;
            }
        }
    }
}

/*
 * Walk /proc/<pid>/fd, but open fdinfo only for descriptors that point into
 * /dev/dri: a process with hundreds of sockets or files pays one readlink
 * each, not one open+read of fdinfo. Several fds of the same DRM client
 * repeat the same counters, so they are deduplicated by drm-client-id.
 * A process that is not a DRM client keeps gpu = -1 and gpu_mem = unknown.
 */
static void gpu_scan_proc(int pid, proc_t *p, int rootfd)
{
    static _Alignas(8) char dbuf[8192];
    static char buf[GPU_FDINFO_MAX];
    char rel[64], target[512];
    unsigned long long clients[GPU_MAX_CLIENTS];
    int nclients = 0, fd;

    p->gpu_scanned = 1;
    p->gpu = -1.0;
    p->gpu_mem = ULLONG_MAX;
    p->gpu_time = -1.0;
    p->gpu_neng = 0;

    snprintf(rel, sizeof rel, "%d/fd", pid);
    fd = openat(rootfd, rel, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return;

    for (;;) {
        long n = syscall(SYS_getdents64, fd, dbuf, sizeof dbuf), off = 0;

        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        while (off < n) {
            const struct mtop_dirent64 *de = (const void *)(dbuf + off);
            ssize_t tl, got;
            unsigned long long client, mem_res = 0, mem_tot = 0;
            int have_res = 0, have_tot = 0, i, dup = 0;

            if (de->d_reclen < offsetof(struct mtop_dirent64, d_name) + 1 ||
                off + (long)de->d_reclen > n)
                break;
            off += de->d_reclen;
            if (!is_all_digits(de->d_name))
                continue;

            snprintf(rel, sizeof rel, "%d/fd/%s", pid, de->d_name);
            tl = readlinkat(rootfd, rel, target, sizeof target - 1);
            if (tl < 0)
                continue;
            target[tl] = '\0';
            if (!strstr(target, "/dri/"))
                continue;

            snprintf(rel, sizeof rel, "%d/fdinfo/%s", pid, de->d_name);
            got = slurp_at(rootfd, rel, buf, sizeof buf);
            if (got <= 0)
                continue;

            /*
             * The client id and driver arrive before the counters.
             * strtoull() stops at the newline, so the buffer is left intact
             * for gpu_parse_fdinfo(). Both keys mark a real DRM client.
             */
            {
                char *line = buf, *nl;
                int have_driver = 0, have_client = 0;

                client = 0;
                while (line && *line) {
                    nl = strchr(line, '\n');
                    if (strncmp(line, "drm-driver:", 11) == 0)
                        have_driver = 1;
                    if (strncmp(line, "drm-client-id:", 14) == 0 &&
                        gpu_number(line + 14, &client) == 0)
                        have_client = 1;
                    line = nl ? nl + 1 : NULL;
                }
                dup = !have_driver || !have_client;
            }
            if (dup)
                continue;
            for (i = 0; i < nclients; i++)
                if (clients[i] == client)
                    dup = 1;
            if (dup)
                continue;
            if (nclients < GPU_MAX_CLIENTS)
                clients[nclients++] = client;

            gpu_parse_fdinfo(p, client, buf, &mem_res, &mem_tot,
                             &have_res, &have_tot);
            if (have_res || have_tot) {
                if (p->gpu_mem == ULLONG_MAX)
                    p->gpu_mem = 0;
                p->gpu_mem += have_res ? mem_res : mem_tot;
            }
        }
    }
    close(fd);
}

/*
 * Read one process. All files are opened relative to the cached proc root
 * descriptor, and each one is a single openat()+read()+close(). statm is only
 * touched when SHR is requested because VIRT and RES already come from stat.
 *
 * A process that vanishes (or a file that is empty/truncated) makes this
 * fail; the caller drops the row rather than mixing fields from a different
 * read. Permission errors are counted once per process in the scan.
 */
static int read_proc_at(int pid, const char *name, size_t namelen,
                        proc_t *p, unsigned need)
{
    char rel[64], buf[8192];
    unsigned long long rss_pages = 0;
    unsigned long long page_size = (unsigned long long)sysconst()->page_size;
    int rootfd, denied = 0;
    ssize_t n;

    if (namelen + sizeof "/status" > sizeof rel)
        return -1;
    rootfd = proc_root_fd();
    if (rootfd < 0)
        return -1;

    memset(p, 0, sizeof *p);
    p->pid = pid;
    p->tgid = pid;
    p->nfds = -1;
    p->pss = p->swap = ULLONG_MAX;
    p->io_read = p->io_write = ULLONG_MAX;
    p->io_rrate = p->io_wrate = -1.0;
    p->gpu = -1.0;
    p->gpu_mem = ULLONG_MAX;
    p->gpu_time = -1.0;

    memcpy(rel, name, namelen);
    memcpy(rel + namelen, "/stat", sizeof "/stat");
    n = slurp_at(rootfd, rel, buf, sizeof buf);
    if (n <= 0) {
        if (n < 0 && permission_error())
            denied = 1;
        goto fail;
    }
    if (proc_parse_stat_line(buf, p, &rss_pages) != 0)
        goto fail;
    p->rss = rss_pages * page_size;

    if (need & PROC_NEED_SHR) {
        unsigned long long size_pages = 0, res_pages = 0, shr_pages = 0;

        memcpy(rel + namelen, "/statm", sizeof "/statm");
        n = slurp_at(rootfd, rel, buf, sizeof buf);
        if (n <= 0) {
            if (n < 0 && permission_error())
                denied = 1;
            goto fail;
        }
        if (proc_parse_statm_line(buf, &size_pages, &res_pages, &shr_pages) != 0)
            goto fail;
        if (!p->vsize)
            p->vsize = size_pages * page_size;
        p->rss = res_pages * page_size;
        p->shr = shr_pages * page_size;
    }
    if (need & (PROC_NEED_IO | PROC_NEED_SMAPS)) {
        procinfo_t extra;
        if ((need & PROC_NEED_IO) && pd_io(name, &extra) == PI_YES) {
            p->io_read = extra.read_bytes;
            p->io_write = extra.write_bytes;
        }
        if ((need & PROC_NEED_SMAPS) && pd_mem(name, &extra) == PI_YES) {
            p->pss = extra.pss;
            p->swap = extra.swap;
        }
    }
    if (need & PROC_NEED_FDS)
        p->nfds = proc_count_fds(pid);
    if (need & PROC_NEED_GPU)
        gpu_scan_proc(pid, p, rootfd);
    if (need & PROC_NEED_CGROUP)
        (void)cgroup_get_full(pid, p->starttime);

    if (proc_root_is_procfs()) {
        struct stat st;

        /*
         * On procfs the owner of /proc/<pid> is the process' real uid, so a
         * single fstatat() replaces reading (and the kernel formatting) the
         * whole status file.
         */
        if (fstatat(rootfd, name, &st, 0) != 0) {
            if (permission_error())
                denied = 1;
            goto fail;
        }
        p->uid = st.st_uid;
    } else {
        /*
         * A --proc-root tree is an ordinary directory: st_uid belongs to the
         * fixture owner, not to the simulated process. There the uid can only
         * come from the Uid: line of status, which is fine because synthetic
         * roots are for tests, not for the hot path.
         */
        memcpy(rel + namelen, "/status", sizeof "/status");
        n = slurp_at(rootfd, rel, buf, sizeof buf);
        if (n > 0) {
            char *u = strstr(buf, "Uid:");
            if (u) {
                unsigned uid = 0;
                if (sscanf(u, "Uid: %u", &uid) == 1)
                    p->uid = (uid_t)uid;
            }
        } else if (n < 0 && permission_error()) {
            denied = 1;
        }
    }

    if (denied && g_scanning)
        g_scan_denied++;
    return 0;

fail:
    if (denied && g_scanning)
        g_scan_denied++;
    return -1;
}

/* Private task reader: stat only, owner identity and shared memory are
 * supplied by the caller, without opening a status file for every thread. */
int pd_task(int tgid, int tid, proc_t *p, int *processor)
{
    char path[64], buf[8192];
    unsigned long long pages;
    const char *rp, *field;
    snprintf(path, sizeof path, "%d/task/%d/stat", tgid, tid);
    if (slurp_at(proc_root_fd(), path, buf, sizeof buf) <= 0)
        return -1;
    memset(p, 0, sizeof *p);
    p->pid = tid;
    p->tgid = tgid;
    p->nfds = -1;
    p->pss = p->swap = p->io_read = p->io_write = ULLONG_MAX;
    p->io_rrate = p->io_wrate = -1;
    p->gpu = -1.0;
    p->gpu_mem = ULLONG_MAX;
    p->gpu_time = -1.0;
    if (proc_parse_stat_line(buf, p, &pages))
        return -1;
    p->rss = pages * (unsigned long long)sysconst()->page_size;
    *processor = -1;
    rp = strrchr(buf, ')');
    field = skip_fields(rp + 2, 36); /* field 39 */
    if (*skip_blanks(field)) {
        long cpu;
        if (parse_long(field, &cpu))
            *processor = (int)cpu;
    }
    return 0;
}

int read_one_proc_ex(int pid, proc_t *p, unsigned need)
{
    char name[12];
    size_t len;

    if (pid <= 0)
        return -1;
    len = fmt_pid(name, pid);
    return read_proc_at(pid, name, len, p, need);
}

int read_one_proc(int pid, proc_t *p)
{
    return read_one_proc_ex(pid, p, PROC_NEED_DEFAULT);
}

/* Read field 22 of /proc/<pid>/stat. Returns 0 on success, -1 if it is gone
 * (errno says why: ENOENT/ESRCH for a missing process, EACCES/EPERM when /proc
 * hides it). */
static int read_starttime(int pid, unsigned long long *out)
{
    char path[MTOP_PATH_MAX], buf[4096];
    char *rp;
    unsigned long long st = 0;
    ssize_t n;

    if (proc_path(path, sizeof path, "%d/stat", pid) != 0) {
        errno = ENAMETOOLONG;
        return -1;
    }
    n = slurp(path, buf, sizeof buf);
    if (n <= 0) {
        if (n == 0)
            errno = ESRCH;      /* empty file: no such process */
        return -1;
    }
    rp = strrchr(buf, ')');
    if (!rp || rp[1] != ' ')
        goto bad;
    if (sscanf(rp + 2,
               "%*c %*s %*s %*s %*s %*s %*s %*s %*s %*s "
               "%*s %*s %*s %*s %*s %*s %*s %*s %*s %llu", &st) != 1)
        goto bad;
    *out = st;
    return 0;
bad:
    errno = ESRCH;
    return -1;
}

int proc_starttime_ex(int pid, unsigned long long *out)
{
    return read_starttime(pid, out);
}

unsigned long long proc_starttime(int pid)
{
    unsigned long long st = 0;

    if (read_starttime(pid, &st) != 0)
        return 0;
    return st;
}

/*
 * A pidfd binds the signal to the identity that was checked, closing the
 * window between the starttime read and kill(). Kernels without the
 * syscalls still build and use the old path.
 */
#if defined(SYS_pidfd_open) && defined(SYS_pidfd_send_signal)
#define MTOP_HAVE_PIDFD 1
#endif

int proc_signal_checked(int pid, unsigned long long starttime, int sig)
{
    unsigned long long now;
    int pfd = -1;

    if (pid <= 0) {
        errno = EINVAL;
        return -1;
    }
    /*
     * A synthetic proc root (fixtures, --proc-root) describes a different
     * process namespace. A real pid read from it must never be signalled.
     */
    if (!proc_root_is_procfs()) {
        errno = EPERM;
        return -1;
    }
#ifdef MTOP_HAVE_PIDFD
    pfd = (int)syscall(SYS_pidfd_open, pid, 0);
    if (pfd < 0 && errno != ENOSYS)
        return -1;
#endif
    if (read_starttime(pid, &now) != 0 || now != starttime) {
        /* gone, unreadable or the PID was recycled by another process */
        errno = ESRCH;
        if (pfd >= 0)
            close(pfd);
        return -1;
    }
#ifdef MTOP_HAVE_PIDFD
    if (pfd >= 0) {
        int rc = (int)syscall(SYS_pidfd_send_signal, pfd, sig, NULL, 0);
        int saved = errno;

        close(pfd);
        errno = saved;
        return rc;
    }
#endif
    return kill(pid, sig);
}

static int append_proc(proc_list_t *l, const proc_t *p)
{
    if (l->n == l->cap) {
        size_t cap = l->cap ? l->cap * 2 : 256;
        proc_t *np = realloc(l->items, cap * sizeof *np);
        if (!np)
            return -1;
        l->items = np;
        l->cap = cap;
    }
    l->items[l->n++] = *p;
    return 0;
}

static int append_tasks(proc_list_t *l, const proc_t *owner, unsigned need)
{
    char path[64];
    _Alignas(8) char buf[8192];
    int fd;
    snprintf(path, sizeof path, "%d/task", owner->pid);
    fd = openat(proc_root_fd(), path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return append_proc(l, owner); /* raced or old fixture */
    for (;;) {
        long n = syscall(SYS_getdents64, fd, buf, sizeof buf), off = 0;
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        while (off < n) {
            const struct mtop_dirent64 *e = (const void *)(buf + off);
            proc_t p;
            int cpu;
            if (e->d_reclen < offsetof(struct mtop_dirent64, d_name) + 1 || off + e->d_reclen > n)
                break;
            off += e->d_reclen;
            if (!is_all_digits(e->d_name) || strlen(e->d_name) > 10)
                continue;
            if (pd_task(owner->pid, atoi(e->d_name), &p, &cpu))
                continue;
            if (need & PROC_NEED_CGROUP)
                (void)cgroup_get(p.pid, p.starttime);
            p.uid = owner->uid;
            p.shr = owner->shr;
            p.nfds = owner->nfds;
            p.pss = owner->pss;
            p.swap = owner->swap;
            /* fdinfo describes the process, not each thread: show it on
             * the leader row only, like the process RSS. */
            if (p.pid == owner->pid) {
                p.gpu_scanned = owner->gpu_scanned;
                p.gpu_neng = owner->gpu_neng;
                p.gpu_time = owner->gpu_time;
                p.gpu = owner->gpu;
                p.gpu_mem = owner->gpu_mem;
                memcpy(p.gpu_eng, owner->gpu_eng, sizeof p.gpu_eng);
            }
            /* I/O is per task; do not duplicate aggregate process counters. */
            if (need & PROC_NEED_IO) {
                procinfo_t extra;
                char base[64];
                snprintf(base, sizeof base, "%d/task/%d", owner->pid, p.pid);
                if (pd_io(base, &extra) == PI_YES) {
                    p.io_read = extra.read_bytes;
                    p.io_write = extra.write_bytes;
                }
            }
            if (append_proc(l, &p)) {
                close(fd);
                return -1;
            }
        }
    }
    close(fd);
    return 0;
}

int scan_procs_ex(proc_list_t *l, int *nrun, int *nsleep, int *nstop,
                  int *nzomb, unsigned need)
{
    /*
     * Big buffer so a /proc with thousands of PIDs takes few getdents64()
     * calls. Static: one frame at a time, and no 64 KiB on the stack.
     */
    static _Alignas(8) char buf[65536];
    int rootfd = proc_root_fd();
    int fd;

    l->n = 0;
    *nrun = *nsleep = *nstop = *nzomb = 0;
    g_scan_denied = 0;
    g_scanning = 1;
    if (rootfd < 0) {
        g_scanning = 0;
        return -1;
    }

    /* A fresh descriptor per scan: procfs directory offsets do not need to be
     * trusted across frames, and it is one syscall. */
    fd = openat(rootfd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) {
        g_scanning = 0;
        return -1;
    }

    for (;;) {
        long nread = syscall(SYS_getdents64, fd, buf, sizeof buf);
        long off;

        if (nread < 0) {
            if (errno == EINTR)
                continue;
            close(fd);
            g_scanning = 0;
            return -1;
        }
        if (nread == 0)
            break;

        for (off = 0; off < nread; ) {
            const struct mtop_dirent64 *de = (const void *)(buf + off);
            size_t namelen;
            proc_t p;
            int pid;

            if (de->d_reclen < offsetof(struct mtop_dirent64, d_name) + 1 ||
                off + (long)de->d_reclen > nread) {
                off = nread;
                break;
            }
            off += de->d_reclen;

            if (!is_all_digits(de->d_name))
                continue;
            namelen = strlen(de->d_name);
            if (namelen > 10)       /* cannot be a valid PID */
                continue;
            pid = atoi(de->d_name);

            if (read_proc_at(pid, de->d_name, namelen, &p, need) != 0)
                continue;
            if (((need & PROC_NEED_THREADS) ? append_tasks(l, &p, need) : append_proc(l, &p)) !=
                0) {
                close(fd);
                g_scanning = 0;
                return 0;
            }

            switch (p.state) {
            case 'R': (*nrun)++; break;
            case 'T': case 't': (*nstop)++; break;
            case 'Z': case 'X': (*nzomb)++; break;
            default: (*nsleep)++; break;
            }
        }
    }
    close(fd);
    g_scanning = 0;
    return 0;
}

int scan_procs(proc_list_t *l, int *nrun, int *nsleep, int *nstop, int *nzomb)
{
    return scan_procs_ex(l, nrun, nsleep, nstop, nzomb, PROC_NEED_DEFAULT);
}

/*
 * Previous samples are kept sorted by (pid, starttime), so looking one up is
 * O(log n) instead of a linear scan over every process (which made the whole
 * frame O(n^2) with thousands of processes).
 */
static int cmp_prev(const void *a, const void *b)
{
    const prev_t *x = a;
    const prev_t *y = b;

    if (x->pid != y->pid)
        return x->pid < y->pid ? -1 : 1;
    if (x->starttime != y->starttime)
        return x->starttime < y->starttime ? -1 : 1;
    return 0;
}

static const prev_t *find_prev(const proc_state_t *st, int pid,
                               unsigned long long starttime)
{
    prev_t key;

    if (st->n == 0)
        return NULL;
    key.pid = pid;
    key.starttime = starttime;
    key.ticks = 0;
    return bsearch(&key, st->items, st->n, sizeof *st->items, cmp_prev);
}

void compute_proc_pct(proc_list_t *l, proc_state_t *st,
                      unsigned long long dt, unsigned long long mem_total_kb,
                      int ncpu, unsigned need)
{
    size_t i;
    double total_kb = (double)mem_total_kb;
    double now = mono();

    for (i = 0; i < l->n; i++) {
        proc_t *p = &l->items[i];
        const prev_t *pv;
        unsigned long long ticks = p->utime + p->stime;

        pv = find_prev(st, p->pid, p->starttime);
        if (pv && pv->io_time > 0 && now > pv->io_time && p->io_read != ULLONG_MAX &&
            pv->io_read != ULLONG_MAX && p->io_write != ULLONG_MAX && pv->io_write != ULLONG_MAX &&
            p->io_read >= pv->io_read && p->io_write >= pv->io_write) {
            p->io_rrate = (p->io_read - pv->io_read) / (now - pv->io_time);
            p->io_wrate = (p->io_write - pv->io_write) / (now - pv->io_time);
        }
        /* PSS/SWAP not read this frame (smaps is only read every few
         * seconds, see snapshot.c): keep the last values */
        if (pv && p->pss == ULLONG_MAX && p->swap == ULLONG_MAX) {
            p->pss = pv->pss;
            p->swap = pv->swap;
        }
        /*
         * fdinfo is expensive and read every few seconds (see snapshot.c):
         * between passes the caller leaves gpu_scanned clear, so the raw
         * counters, the timestamp and the last percentage are carried.
         */
        if (p->gpu_scanned) {
            double best = -1.0;

            if (p->gpu_neng > 0 && pv && pv->gpu_neng > 0 &&
                now > pv->gpu_time) {
                double elapsed = now - pv->gpu_time;
                int k;

                for (k = 0; k < p->gpu_neng; k++) {
                    const gpu_eng_t *e = &p->gpu_eng[k];
                    const gpu_eng_t *pe = NULL;
                    double util = -1.0;
                    int j;

                    for (j = 0; j < pv->gpu_neng; j++)
                        if (pv->gpu_eng[j].key == e->key) {
                            pe = &pv->gpu_eng[j];
                            break;
                        }
                    if (!pe)
                        continue;
                    if (e->have_ns && pe->have_ns && e->ns >= pe->ns) {
                        unsigned cap = e->capacity ? e->capacity : 1;

                        util = (double)(e->ns - pe->ns) /
                               (elapsed * 1e9) * 100.0 / (double)cap;
                    } else if (e->have_cycles && pe->have_cycles &&
                               e->have_total && pe->have_total &&
                               e->cycles >= pe->cycles &&
                               e->total > pe->total) {
                        util = (double)(e->cycles - pe->cycles) * 100.0 /
                               (double)(e->total - pe->total);
                    }
                    if (util > best)
                        best = util;
                }
            }
            p->gpu = best;
            p->gpu_time = now;
        } else if ((need & PROC_NEED_GPU) && pv) {
            p->gpu = pv->gpu;
            p->gpu_mem = pv->gpu_mem;
            p->gpu_neng = pv->gpu_neng;
            p->gpu_time = pv->gpu_time;
            memcpy(p->gpu_eng, pv->gpu_eng, sizeof p->gpu_eng);
        }
        p->pcpu = 0.0;
        if (dt > 0) {
            pv = find_prev(st, p->pid, p->starttime);
            if (pv != NULL && ticks >= pv->ticks) {
                unsigned long long d = ticks - pv->ticks;
                /* 100% = one core saturated, so scale by the core count */
                p->pcpu = 100.0 * (double)d * (double)ncpu / (double)dt;
            } else if (!st->have_prev) {
                /* very first frame: average since boot, like top */
                p->pcpu = 100.0 * (double)ticks * (double)ncpu / (double)dt;
            }
        }

        p->pmem = total_kb > 0
                      ? 100.0 * (double)(p->rss / 1024ULL) / total_kb
                      : 0.0;
    }
}

void proc_state_save(proc_state_t *st, const proc_list_t *l)
{
    size_t i;
    double now = mono();

    if (st->n != l->n) {
        prev_t *np = realloc(st->items, (l->n ? l->n : 1) * sizeof *np);
        if (!np)
            return;
        st->items = np;
    }
    for (i = 0; i < l->n; i++) {
        st->items[i].io_read = l->items[i].io_read;
        st->items[i].io_write = l->items[i].io_write;
        st->items[i].io_time = now;
        st->items[i].pid = l->items[i].pid;
        st->items[i].starttime = l->items[i].starttime;
        st->items[i].ticks = l->items[i].utime + l->items[i].stime;
        st->items[i].pss = l->items[i].pss;
        st->items[i].swap = l->items[i].swap;
        st->items[i].gpu = l->items[i].gpu;
        st->items[i].gpu_mem = l->items[i].gpu_mem;
        st->items[i].gpu_time = l->items[i].gpu_time;
        st->items[i].gpu_neng = l->items[i].gpu_neng;
        memcpy(st->items[i].gpu_eng, l->items[i].gpu_eng,
               sizeof st->items[i].gpu_eng);
    }
    st->n = l->n;
    if (st->n > 1)
        qsort(st->items, st->n, sizeof *st->items, cmp_prev);
}

int cmp_proc(const proc_t *x, const proc_t *y, int key)
{
    int r = 0;

    switch (key) {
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

/* qsort() cannot take a third argument, so keep the key here. */
static int g_sort_key = 'P';

static int cmp_thunk(const void *a, const void *b)
{
    return cmp_proc(a, b, g_sort_key);
}

void proc_sort(proc_list_t *l, int key)
{
    size_t i;

    /* qsort(NULL, 0, ...) is formally invalid, and there is nothing to sort. */
    if (!l->items || l->n < 2)
        return;

    g_sort_key = key;
    /*
     * /proc usually lists PIDs in ascending order, so the previous frame's
     * array is often already sorted for 'N' (and stays so). Checking once is
     * O(n) and avoids a qsort of every proc_t when there is nothing to do.
     */
    for (i = 1; i < l->n; i++)
        if (cmp_proc(&l->items[i - 1], &l->items[i], key) > 0)
            break;
    if (i == l->n)
        return;
    qsort(l->items, l->n, sizeof *l->items, cmp_thunk);
}

int proc_renice_checked(int pid, unsigned long long starttime, int nice)
{
    unsigned long long now;

    if (pid <= 0) {
        errno = EINVAL;
        return -1;
    }
    /* Same rule as proc_signal_checked(): a fixture pid is not real. */
    if (!proc_root_is_procfs()) {
        errno = EPERM;
        return -1;
    }
    /* Refuse a recycled PID, exactly like proc_signal_checked(). */
    if (read_starttime(pid, &now) != 0 || now != starttime) {
        errno = ESRCH;
        return -1;
    }
    /*
     * setpriority() has no pidfd variant, so a PID recycled between the
     * check above and this call could still be reniced. It cannot be
     * signalled, and the window is limited to the uid's own processes.
     */
    if (nice < -20)
        nice = -20;
    else if (nice > 19)
        nice = 19;
    return setpriority(PRIO_PROCESS, pid, nice);
}

int proc_count_fds(int pid)
{
    char rel[32], buf[4096];
    size_t len;
    int rootfd, fd, count = 0;

    if (pid <= 0)
        return -1;
    rootfd = proc_root_fd();
    if (rootfd < 0)
        return -1;

    len = fmt_pid(rel, pid);
    if (len + sizeof "/fd" > sizeof rel)
        return -1;
    memcpy(rel + len, "/fd", sizeof "/fd");

    fd = openat(rootfd, rel, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return -1;

    for (;;) {
        long nread = syscall(SYS_getdents64, fd, buf, sizeof buf);
        long off;

        if (nread < 0) {
            if (errno == EINTR)
                continue;
            close(fd);
            return -1;
        }
        if (nread == 0)
            break;

        for (off = 0; off < nread; ) {
            const struct mtop_dirent64 *de = (const void *)(buf + off);

            if (de->d_reclen < offsetof(struct mtop_dirent64, d_name) + 1 ||
                off + (long)de->d_reclen > nread) {
                off = nread;
                break;
            }
            off += de->d_reclen;
            if (de->d_name[0] == '.' &&
                (de->d_name[1] == '\0' ||
                 (de->d_name[1] == '.' && de->d_name[2] == '\0')))
                continue;
            count++;
        }
    }
    close(fd);
    return count;
}
