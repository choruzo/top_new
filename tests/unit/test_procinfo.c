#define _GNU_SOURCE
#include "procinfo.h"
#include "procdata.h"
#include "util.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char root[] = "/tmp/mtop-detail-XXXXXX";
static void put(const char *rel, const char *data, size_t len)
{
    char path[512];
    int fd;
    snprintf(path, sizeof path, "%s/%s", root, rel);
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    assert(fd >= 0);
    assert(write(fd, data, len) == (ssize_t)len);
    assert(!close(fd));
}
static void text(const char *rel, const char *data)
{
    put(rel, data, strlen(data));
}
static void dir(const char *rel)
{
    char p[512];
    snprintf(p, sizeof p, "%s/%s", root, rel);
    assert(!mkdir(p, 0700));
}
static void rmfile(const char *rel)
{
    char p[512];
    snprintf(p, sizeof p, "%s/%s", root, rel);
    assert(!unlink(p));
}
static void copy(const char *from, const char *to)
{
    char b[8192];
    ssize_t n = slurp(from, b, sizeof b);
    assert(n >= 0);
    put(to, b, (size_t)n);
}
static void status(unsigned uid)
{
    char b[1024];
    snprintf(b, sizeof b,
             "Uid: %u 123 0 0\nGid: 456 789 0 0\nVmPeak: 200 kB\nVmHWM: 100 "
             "kB\nvoluntary_ctxt_switches: 11\nnonvoluntary_ctxt_switches: 12\n",
             uid);
    text("3/status", b);
}
int main(void)
{
    procinfo_t *p;
    proc_t proc;
    char path[512];
    double now;
    assert(mkdtemp(root));
    dir("3");
    dir("3/fd");
    dir("3/task");
    dir("3/task/3");
    dir("3/task/8");
    copy("tests/fixtures/basic/3/stat", "3/stat");
    copy("tests/fixtures/basic/3/io", "3/io");
    copy("tests/fixtures/basic/3/smaps_rollup", "3/smaps_rollup");
    copy("tests/fixtures/basic/3/task/3/stat", "3/task/3/stat");
    copy("tests/fixtures/basic/3/task/83/stat", "3/task/8/stat");
    text("3/cgroup", "0::/user.slice/session.scope\n");
    status((unsigned)getuid());
    put("3/cmdline", "hello\0world\n\0", 13);
    put("3/environ", "A=B\0C=D\0", 8);
    text("3/fd/0", "");
    snprintf(path, sizeof path, "%s/3/cwd", root);
    assert(!symlink("/tmp", path));
    snprintf(path, sizeof path, "%s/3/exe", root);
    assert(!symlink("/bin/test (deleted)", path));
    proc_root_set(root);
    sysconst_init();
    p = procinfo_open(3, 30);
    assert(p && p->alive);
    assert(!strcmp(p->comm, "my (weird) proc") && p->state == 'R' && p->ppid == 3);
    assert(p->ruid == getuid() && p->euid == 123 && p->rgid == 456 && p->egid == 789);
    assert(p->vm_peak == 200 * 1024 && p->vm_hwm == 100 * 1024 && p->vol_ctxt == 11 &&
           p->invol_ctxt == 12);
    assert(p->priority == 20 && p->nice == 0 && p->nthreads == 1 && p->utime == 200 &&
           p->stime == 100 && p->vsize == 6144000 &&
           p->rss == 750 * (unsigned long long)sysconst()->page_size);
    assert(p->have_cmdline == PI_YES && !strcmp(p->cmdline, "hello world\n"));
    assert(p->have_cwd == PI_YES && !strcmp(p->cwd, "/tmp") && p->have_exe == PI_YES &&
           !strcmp(p->exe, "/bin/test (deleted)"));
    assert(p->have_io == PI_YES && p->rchar == 1000 && p->wchar == 2000 && p->syscr == 10 &&
           p->syscw == 20 && p->read_bytes == 4096 && p->write_bytes == 8192 && p->read_rate < 0);
    assert(p->have_mem == PI_YES && p->pss == 80 * 1024 && p->swap == 7 * 1024 &&
           p->anon == 60 * 1024 && p->file == 15 * 1024 && p->shmem == 5 * 1024);
    assert(p->have_fds == PI_YES && p->nfds == 1 && p->have_env == PI_YES && p->env_len == 8 &&
           !memcmp(p->env, "A=B\0C=D\0", 8));
    assert(p->have_cgroup == PI_YES && !strcmp(p->cgroup, "/user.slice/session.scope") &&
           !strcmp(cgroup_get(3, 30), "user.slice/session.scope"));
    assert(p->nthreads_read == 2 && p->threads[0].tid == 3 && p->threads[1].tid == 8 &&
           p->threads[0].processor == 2 && p->threads[0].pcpu < 0);
    {
        char statbuf[8192];
        ssize_t n = slurp("tests/fixtures/basic/3/task/83/stat", statbuf, sizeof statbuf);
        char *ticks = strstr(statbuf, " 50 10 ");
        assert(n > 0 && ticks);
        memcpy(ticks, " 70 10 ", 7);
        put("3/task/8/stat", statbuf, (size_t)n);
    }
    now = mono() + 2;
    text("3/io", "read_bytes: 8192\nwrite_bytes: 16384\n");
    assert(!procinfo_refresh(p, now));
    assert(p->read_rate > 0 && p->write_rate > 0 && p->pcpu == 0 && p->threads[1].pcpu > 0);
    {
        char *env = p->env;
        pi_thread_t *threads = p->threads;
        assert(!procinfo_refresh(p, now + 1));
        assert(env == p->env && threads == p->threads);
    }
    status((unsigned)getuid() + 1);
    assert(!procinfo_refresh(p, now + 2));
    assert(p->have_env == PI_DENIED && !p->env_len && !*p->env);
    rmfile("3/smaps_rollup");
    text("3/smaps", "Rss: 100 kB\nPss: 50 kB\nAnonymous: 40 kB\nSwap: 1 kB\nRss: 20 kB\nPss: 10 "
                    "kB\nAnonymous: 10 kB\nSwap: 2 kB\n");
    assert(!procinfo_refresh(p, now + 3));
    assert(p->pss == 60 * 1024 && p->swap == 3 * 1024 && p->anon == 50 * 1024 &&
           p->file == 70 * 1024 && p->shmem == 0);
    {
        static const struct {
            const char *line, *want;
        } cases[] = {
            {"0::/system.slice/docker-1234567890abcdef.scope\n", "docker 1234567890ab"},
            {"1:cpu:/docker/abcdef1234567890\n", "docker abcdef123456"},
            {"0::/system.slice/cri-containerd-abcdef1234567890.scope\n", "containerd abcdef123456"},
            {"0::/containerd/1234567890abcdef\n", "containerd 1234567890ab"},
            {"0::/libpod-1234567890abcdef.scope\n", "podman 1234567890ab"},
            {"0::/libpod/abcdef1234567890\n", "podman abcdef123456"},
            {"0::/lxc/ubuntu\n", "lxc ubuntu"},
            {"0::/lxc.payload.alpine\n", "lxc alpine"},
            {"0::/kubepods/besteffort/pod123/abcdef1234567890\n", "k8s abcdef123456"},
            {"0::/kubepods.slice/kubepods-pod123.slice/cri-containerd-1234567890ab.scope\n",
             "containerd 1234567890ab"},
            {"0::/user.slice/session.scope\n", ""},
            {"1:cpu:/a/b\n2:memory:/long/path/last\n", ""}};
        for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
            text("3/cgroup", cases[i].line);
            assert(!procinfo_refresh(p, now + 4 + i));
            assert(!strcmp(p->container, cases[i].want));
        }
        cgroup_free();
        assert(!strcmp(cgroup_get(3, 30), "path/last"));
        proc_t entry = {.pid = 3, .starttime = 31};
        cgroup_gc(&entry, 1);
        text("3/cgroup", "0::/new/path\n");
        assert(!strcmp(cgroup_get(3, 31), "new/path"));
    }
    /* Large environ and streaming smaps exercise growth and chunk boundaries. */
    {
        char env[20000];
        char maps[20000];
        size_t used = 0;
        memset(env, 'x', sizeof env);
        env[1] = '=';
        env[sizeof env - 1] = 0;
        status((unsigned)getuid());
        put("3/environ", env, sizeof env);
        for (int i = 0; i < 500; i++)
            used += (size_t)snprintf(maps + used, sizeof maps - used, "Pss: 1 kB\nSwap: 2 kB\n");
        put("3/smaps", maps, used);
        assert(!procinfo_refresh(p, now + 25));
        assert(p->env_len == sizeof env && p->pss == 500 * 1024 && p->swap == 1000 * 1024);
        char *saved = p->env;
        assert(!procinfo_refresh(p, now + 26));
        assert(saved == p->env);
    }
    rmfile("3/io");
    rmfile("3/smaps");
    rmfile("3/cmdline");
    rmfile("3/cwd");
    rmfile("3/exe");
    rmfile("3/cgroup");
    status((unsigned)getuid());
    rmfile("3/environ");
    assert(!procinfo_refresh(p, now + 30));
    assert(p->have_io == PI_NO && p->read_rate < 0 && p->have_mem == PI_NO &&
           p->have_cmdline == PI_NO && p->have_cwd == PI_NO && p->have_exe == PI_NO &&
           p->have_cgroup == PI_NO && p->have_env == PI_NO);
    rmfile("3/fd/0");
    snprintf(path, sizeof path, "%s/3/fd", root);
    assert(!rmdir(path));
    assert(!procinfo_refresh(p, now + 30.5));
    assert(p->have_fds == PI_NO && p->nfds == -1);
    dir("3/fd");
    text("3/fd/0", "");
    assert(!read_one_proc_ex(3, &proc, 0));
    assert(proc.io_read == ULLONG_MAX && proc.pss == ULLONG_MAX && proc.nfds == -1);
    assert(!read_one_proc_ex(3, &proc, PROC_NEED_IO | PROC_NEED_SMAPS | PROC_NEED_FDS));
    assert(proc.io_rrate < 0 && proc.io_read == ULLONG_MAX && proc.pss == ULLONG_MAX &&
           proc.nfds == 1);
    text("3/stat", "3 (replacement) S 0 0 0 0 0 0 0 0 0 0 0 0 0 0 20 0 1 0 999 0 0\n");
    assert(procinfo_refresh(p, now + 31) == -1 && !p->alive && !strcmp(p->comm, "my (weird) proc"));
    procinfo_close(p);
    p = procinfo_open(9999, 1);
    assert(p && !p->alive);
    procinfo_close(p);
    /* Global thread scan preserves process-state header counts. */
    proc_root_set("tests/fixtures/basic");
    {
        proc_list_t l;
        int r, s, t, z;
        proc_list_init(&l);
        assert(!scan_procs_ex(&l, &r, &s, &t, &z, PROC_NEED_THREADS));
        int found = 0;
        for (size_t i = 0; i < l.n; i++)
            if (l.items[i].pid == 83) {
                assert(l.items[i].tgid == 3 && l.items[i].uid == 0 &&
                       !strcmp(l.items[i].comm, "worker thread"));
                found = 1;
            }
        assert(found && r == 1);
        proc_list_free(&l);
    }
    /* Rates use the matching (tid, starttime), never a recycled tid. */
    {
        proc_list_t l;
        proc_state_t st;
        int r, s, t, z;
        proc_list_init(&l);
        proc_state_init(&st);
        assert(!scan_procs_ex(&l, &r, &s, &t, &z, PROC_NEED_THREADS | PROC_NEED_IO));
        proc_state_save(&st, &l);
        st.have_prev = 1;
        for (size_t i = 0; i < st.n; i++)
            st.items[i].io_time = mono() - 2;
        for (size_t i = 0; i < l.n; i++)
            if (l.items[i].pid == 83) {
                proc_t *q = &l.items[i];
                q->utime += 10;
                q->io_read += 4096;
                q->io_write += 8192;
                compute_proc_pct(&l, &st, 200, 1000000, 2, 0);
                assert(q->pcpu == 10 && q->io_rrate > 1900 && q->io_rrate < 2100 &&
                       q->io_wrate > 3900 && q->io_wrate < 4200);
                q->starttime++;
                q->io_rrate = q->io_wrate = -1;
                compute_proc_pct(&l, &st, 200, 1000000, 2, 0);
                assert(q->pcpu == 0 && q->io_rrate < 0);
            }
        proc_state_free(&st);
        proc_list_free(&l);
    }
    cgroup_free();
    proc_root_set("/proc");
    /* Delete only the fixed files/directories created above. */
    rmfile("3/stat");
    rmfile("3/status");
    rmfile("3/fd/0");
    rmfile("3/task/3/stat");
    rmfile("3/task/8/stat");
    const char *dirs[] = {"3/task/3", "3/task/8", "3/task", "3/fd", "3"};
    for (size_t i = 0; i < 5; i++) {
        snprintf(path, sizeof path, "%s/%s", root, dirs[i]);
        assert(!rmdir(path));
    }
    assert(!rmdir(root));
    puts("process detail, optional readers, cgroup containers and threads: ok");
    return 0;
}
