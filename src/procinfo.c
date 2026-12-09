/* Process detail handle and bounded shared /proc readers. */
#define _GNU_SOURCE
#include "procinfo.h"
#include "procdata.h"
#include "util.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/syscall.h>

/* The public handle is the first member; scratch storage stays private. */
typedef struct {
    procinfo_t pi;
    double now;
    int sampled, io_valid;
    size_t env_cap, thread_cap, old_cap;
    pi_thread_t *old;
    unsigned long long *starts, *old_starts;
} detail_t;

static int availability(void)
{
    return errno == EACCES || errno == EPERM ? PI_DENIED : PI_NO;
}
static int text_at(const char *base, const char *file, char *b, size_t n)
{
    char path[128];
    snprintf(path, sizeof path, "%s/%s", base, file);
    if (slurp_at(proc_root_fd(), path, b, n) < 0) {
        b[0] = 0;
        return availability();
    }
    return PI_YES;
}

int pd_io(const char *base, procinfo_t *o)
{
    char b[2048], *s;
    int have = text_at(base, "io", b, sizeof b), found = 0;
    o->rchar = o->wchar = o->syscr = o->syscw = o->read_bytes = o->write_bytes = 0;
    if (have != PI_YES)
        return have;
    for (s = b; s && *s;) {
        char key[64];
        unsigned long long v;
        if (sscanf(s, "%63[^:]: %llu", key, &v) == 2) {
            if (!strcmp(key, "rchar"))
                o->rchar = v;
            else if (!strcmp(key, "wchar"))
                o->wchar = v;
            else if (!strcmp(key, "syscr"))
                o->syscr = v;
            else if (!strcmp(key, "syscw"))
                o->syscw = v;
            if (!strcmp(key, "read_bytes")) {
                o->read_bytes = v;
                found |= 1;
            }
            if (!strcmp(key, "write_bytes")) {
                o->write_bytes = v;
                found |= 2;
            }
        }
        s = strchr(s, '\n');
        if (s)
            s++;
    }
    return found == 3 ? PI_YES : PI_NO;
}

/* Streaming smaps parser: bounded storage even for very many mappings. */
int pd_mem(const char *base, procinfo_t *o)
{
    char path[128], buf[8192], line[256];
    size_t used = 0;
    unsigned long long rss = 0, anonymous = 0, pa = 0, pf = 0, ps = 0;
    int fd, found = 0, split = 0;
    ssize_t n;
    o->pss = o->swap = o->anon = o->file = o->shmem = 0;
    snprintf(path, sizeof path, "%s/smaps_rollup", base);
    fd = openat(proc_root_fd(), path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        snprintf(path, sizeof path, "%s/smaps", base);
        fd = openat(proc_root_fd(), path, O_RDONLY | O_CLOEXEC);
    }
    if (fd < 0)
        return availability();
    for (;;) {
        n = read(fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        for (ssize_t i = 0; i < n; i++) {
            if (buf[i] != '\n') {
                if (used + 1 < sizeof line)
                    line[used++] = buf[i];
                continue;
            }
            line[used] = 0;
            used = 0;
            {
                char key[64];
                unsigned long long v;
                if (sscanf(line, "%63[^:]: %llu", key, &v) != 2)
                    continue;
                v *= 1024;
                if (!strcmp(key, "Pss")) {
                    o->pss += v;
                    found = 1;
                } else if (!strcmp(key, "Swap"))
                    o->swap += v;
                else if (!strcmp(key, "Rss"))
                    rss += v;
                else if (!strcmp(key, "Anonymous"))
                    anonymous += v;
                else if (!strcmp(key, "Pss_Anon")) {
                    pa += v;
                    split = 1;
                } else if (!strcmp(key, "Pss_File"))
                    pf += v;
                else if (!strcmp(key, "Pss_Shmem"))
                    ps += v;
            }
        }
    }
    {
        int saved = errno;
        close(fd);
        errno = saved;
    }
    if (n < 0)
        return availability();
    o->anon = split ? pa : anonymous;
    o->file = split ? pf : (rss >= anonymous ? rss - anonymous : 0);
    o->shmem = split ? ps : 0;
    return found ? PI_YES : PI_NO;
}

static void detect_container(const char *s, char *out)
{
    static const struct {
        const char *tag, *kind;
    } tags[] = {{"docker-", "docker"},
                {"/docker/", "docker"},
                {"cri-containerd-", "containerd"},
                {"/containerd/", "containerd"},
                {"libpod-", "podman"},
                {"/libpod/", "podman"},
                {"/lxc/", "lxc"},
                {"/lxc.payload.", "lxc"},
                {"/lxc.payload/", "lxc"},
                {"/kubepods", "k8s"}};
    size_t i;
    out[0] = 0;
    for (i = 0; i < sizeof tags / sizeof tags[0]; i++) {
        const char *p = strstr(s, tags[i].tag);
        size_t n;
        if (!p)
            continue;
        p += strlen(tags[i].tag);
        if (!strcmp(tags[i].kind, "k8s")) {
            const char *last = strrchr(s, '/');
            p = last ? last + 1 : p;
        }
        n = strcspn(p, "/.\n:");
        if (n > 12)
            n = 12;
        snprintf(out, 64, "%s %.*s", tags[i].kind, (int)n, p);
        return;
    }
}
int pd_cgroup(int pid, char *out, size_t cap, char *container)
{
    char base[32], raw[PI_TEXT_MAX], *s;
    int have;
    size_t best = 0;
    int v2 = 0;
    snprintf(base, sizeof base, "%d", pid);
    have = text_at(base, "cgroup", raw, sizeof raw);
    out[0] = 0;
    container[0] = 0;
    if (have != PI_YES)
        return have;
    detect_container(raw, container);
    /* v2 uses its path; v1 keeps the original lines for the detail view. */
    for (s = raw; s && *s;) {
        char *end = strchr(s, '\n');
        size_t len = end ? (size_t)(end - s) : strlen(s);
        if (len >= 3 && !strncmp(s, "0::", 3)) {
            best = len - 3;
            if (best >= cap)
                best = cap - 1;
            memcpy(out, s + 3, best);
            out[best] = 0;
            v2 = 1;
            break;
        }
        s = end ? end + 1 : NULL;
    }
    if (!v2)
        snprintf(out, cap, "%s", raw);
    return *out ? PI_YES : PI_NO;
}

struct dent {
    unsigned long long ino;
    long long off;
    unsigned short len;
    unsigned char type;
    char name[];
};
static int thread_cmp(const void *a, const void *b)
{
    const pi_thread_t *x = a, *y = b;
    return (x->tid > y->tid) - (x->tid < y->tid);
}
static void threads_refresh(detail_t *d, double elapsed)
{
    procinfo_t *p = &d->pi;
    char path[64];
    _Alignas(8) char buf[8192];
    int fd, oldn = p->nthreads_read;
    if ((size_t)oldn > d->old_cap) {
        size_t cap = (size_t)oldn;
        pi_thread_t *o = realloc(d->old, cap * sizeof *o);
        unsigned long long *st;
        if (!o)
            return;
        d->old = o;
        st = realloc(d->old_starts, cap * sizeof *st);
        if (!st)
            return;
        d->old_starts = st;
        d->old_cap = cap;
    }
    if (oldn) {
        memcpy(d->old, p->threads, (size_t)oldn * sizeof *p->threads);
        memcpy(d->old_starts, d->starts, (size_t)oldn * sizeof *d->starts);
    }
    p->nthreads_read = 0;
    snprintf(path, sizeof path, "%d/task", p->pid);
    fd = openat(proc_root_fd(), path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return;
    for (;;) {
        long n = syscall(SYS_getdents64, fd, buf, sizeof buf), off = 0;
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        while (off < n) {
            struct dent *e = (void *)(buf + off);
            proc_t t;
            pi_thread_t *q;
            int cpu;
            if (e->len < offsetof(struct dent, name) + 1 || off + e->len > n)
                break;
            off += e->len;
            if (!is_all_digits(e->name) || strlen(e->name) > 10)
                continue;
            if (pd_task(p->pid, atoi(e->name), &t, &cpu))
                continue;
            if ((size_t)p->nthreads_read == d->thread_cap) {
                size_t cap = d->thread_cap ? d->thread_cap * 2 : 16;
                pi_thread_t *a = realloc(p->threads, cap * sizeof *a);
                unsigned long long *st;
                if (!a)
                    goto done;
                p->threads = a;
                st = realloc(d->starts, cap * sizeof *st);
                if (!st)
                    goto done;
                d->starts = st;
                d->thread_cap = cap;
            }
            q = &p->threads[p->nthreads_read];
            memset(q, 0, sizeof *q);
            q->tid = t.pid;
            memcpy(q->comm, t.comm, sizeof q->comm);
            q->state = t.state;
            q->priority = t.priority;
            q->nice = t.nice;
            q->processor = cpu;
            q->ticks = t.utime + t.stime;
            q->pcpu = -1;
            if (elapsed > 0) {
                int lo = 0, hi = oldn;
                while (lo < hi) {
                    int mid = lo + (hi - lo) / 2;
                    if (d->old[mid].tid < q->tid)
                        lo = mid + 1;
                    else
                        hi = mid;
                }
                if (lo < oldn && d->old[lo].tid == q->tid && d->old_starts[lo] == t.starttime &&
                    q->ticks >= d->old[lo].ticks)
                    q->pcpu = 100.0 * (q->ticks - d->old[lo].ticks) / sysconst()->hz / elapsed;
            }
            d->starts[p->nthreads_read++] = t.starttime;
        }
    }
done:
    close(fd);
    /* Sort both arrays together; thread counts are usually small. */
    for (int i = 1; i < p->nthreads_read; i++)
        for (int j = i; j > 0 && thread_cmp(&p->threads[j - 1], &p->threads[j]) > 0; j--) {
            pi_thread_t t = p->threads[j];
            unsigned long long st = d->starts[j];
            p->threads[j] = p->threads[j - 1];
            d->starts[j] = d->starts[j - 1];
            p->threads[j - 1] = t;
            d->starts[j - 1] = st;
        }
}

procinfo_t *procinfo_open(int pid, unsigned long long starttime)
{
    detail_t *d = calloc(1, sizeof *d);
    if (!d)
        return NULL;
    d->pi.pid = pid;
    d->pi.starttime = starttime;
    d->pi.alive = 1;
    procinfo_refresh(&d->pi, mono());
    return &d->pi;
}
int procinfo_refresh(procinfo_t *p, double now)
{
    detail_t *d = (detail_t *)p;
    proc_t t;
    char base[32], b[8192], *s;
    double elapsed = d->sampled ? now - d->now : 0;
    unsigned long long oldticks = p->utime + p->stime, rd = p->read_bytes, wr = p->write_bytes;
    if (!p->alive)
        return -1;
    if (read_one_proc_ex(p->pid, &t, 0) || t.starttime != p->starttime) {
        p->alive = 0;
        return -1;
    }
    memcpy(p->comm, t.comm, sizeof p->comm);
    p->state = t.state;
    p->ppid = t.ppid;
    p->priority = t.priority;
    p->nice = t.nice;
    p->nthreads = t.nthreads;
    p->vsize = t.vsize;
    p->rss = t.rss;
    p->utime = t.utime;
    p->stime = t.stime;
    p->pcpu = elapsed > 0 && t.utime + t.stime >= oldticks
                  ? 100.0 * (t.utime + t.stime - oldticks) / sysconst()->hz / elapsed
                  : -1;
    snprintf(base, sizeof base, "%d", p->pid);
    /* Never authorize environ from a missing status or directory owner. */
    {
        int uid_known = 0;
        p->ruid = p->euid = (uid_t)-1;
        p->rgid = p->egid = (gid_t)-1;
        p->vm_peak = p->vm_hwm = p->vol_ctxt = p->invol_ctxt = 0;
        if (text_at(base, "status", b, sizeof b) == PI_YES)
            for (s = b; s && *s;) {
                unsigned a, c;
                unsigned long long v;
                if (sscanf(s, "Uid: %u %u", &a, &c) == 2) {
                    p->ruid = a;
                    p->euid = c;
                    uid_known = 1;
                }
                if (sscanf(s, "Gid: %u %u", &a, &c) == 2) {
                    p->rgid = a;
                    p->egid = c;
                }
                if (sscanf(s, "VmPeak: %llu", &v) == 1)
                    p->vm_peak = v * 1024;
                if (sscanf(s, "VmHWM: %llu", &v) == 1)
                    p->vm_hwm = v * 1024;
                if (sscanf(s, "voluntary_ctxt_switches: %llu", &v) == 1)
                    p->vol_ctxt = v;
                if (sscanf(s, "nonvoluntary_ctxt_switches: %llu", &v) == 1)
                    p->invol_ctxt = v;
                s = strchr(s, '\n');
                if (s)
                    s++;
            }
        p->env_len = 0;
        if (p->env)
            p->env[0] = 0;
        p->have_env = PI_DENIED;
        if (uid_known && p->ruid == getuid()) {
            char path[64];
            int fd;
            snprintf(path, sizeof path, "%s/environ", base);
            fd = openat(proc_root_fd(), path, O_RDONLY | O_CLOEXEC);
            if (fd < 0)
                p->have_env = availability();
            else {
                p->have_env = PI_YES;
                for (;;) {
                    ssize_t n;
                    if (d->env_cap - p->env_len < 4097) {
                        size_t cap = d->env_cap ? d->env_cap * 2 : 8192;
                        char *v = realloc(p->env, cap);
                        if (!v) {
                            p->have_env = PI_NO;
                            break;
                        }
                        p->env = v;
                        d->env_cap = cap;
                    }
                    n = read(fd, p->env + p->env_len, d->env_cap - p->env_len - 1);
                    if (n < 0 && errno == EINTR)
                        continue;
                    if (n < 0) {
                        p->have_env = availability();
                        break;
                    }
                    if (!n)
                        break;
                    p->env_len += (size_t)n;
                }
                close(fd);
                if (p->have_env != PI_YES)
                    p->env_len = 0;
                if (p->env)
                    p->env[p->env_len] = 0;
            }
        }
    }
    {
        char path[64];
        ssize_t n;
        snprintf(path, sizeof path, "%s/cmdline", base);
        n = slurp_at(proc_root_fd(), path, p->cmdline, sizeof p->cmdline);
        p->have_cmdline = n < 0 ? availability() : PI_YES;
        if (n < 0)
            p->cmdline[0] = 0;
        else {
            while (n > 0 && !p->cmdline[n - 1])
                n--;
            for (ssize_t i = 0; i < n; i++)
                if (!p->cmdline[i])
                    p->cmdline[i] = ' ';
            p->cmdline[n] = 0;
        }
    }
    {
        char path[64];
        ssize_t n;
        snprintf(path, sizeof path, "%s/cwd", base);
        n = readlinkat(proc_root_fd(), path, p->cwd, sizeof p->cwd - 1);
        p->have_cwd = n < 0 ? availability() : PI_YES;
        p->cwd[n < 0 ? 0 : n] = 0;
        snprintf(path, sizeof path, "%s/exe", base);
        n = readlinkat(proc_root_fd(), path, p->exe, sizeof p->exe - 1);
        p->have_exe = n < 0 ? availability() : PI_YES;
        p->exe[n < 0 ? 0 : n] = 0;
    }
    p->have_io = pd_io(base, p);
    p->read_rate = p->write_rate = -1;
    if (p->have_io == PI_YES && d->io_valid && elapsed > 0 && p->read_bytes >= rd &&
        p->write_bytes >= wr) {
        p->read_rate = (p->read_bytes - rd) / elapsed;
        p->write_rate = (p->write_bytes - wr) / elapsed;
    }
    d->io_valid = p->have_io == PI_YES;
    p->have_mem = pd_mem(base, p);
    p->nfds = proc_count_fds(p->pid);
    p->have_fds = p->nfds < 0 ? availability() : PI_YES;
    p->have_cgroup = pd_cgroup(p->pid, p->cgroup, sizeof p->cgroup, p->container);
    threads_refresh(d, elapsed);
    d->now = now;
    d->sampled = 1;
    return 0;
}
void procinfo_close(procinfo_t *p)
{
    detail_t *d = (detail_t *)p;
    if (!p)
        return;
    free(p->env);
    free(p->threads);
    free(d->old);
    free(d->starts);
    free(d->old_starts);
    free(d);
}
