/*
 * test_proc.c - unit tests for the stat fields added in phase 2: ppid (field
 * 4) and flags (field 9), plus the PROC_F_KTHREAD marker. The fixture root is
 * an ordinary directory, so the uid still comes from status.
 */
#define _GNU_SOURCE

#include <errno.h>
#include <limits.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "proc.h"
#include "util.h"

static int g_checks;
static int g_failures;

static void check(int cond, const char *name)
{
    g_checks++;
    if (cond) {
        printf("ok   %s\n", name);
    } else {
        printf("FAIL %s\n", name);
        g_failures++;
    }
}

static pid_t start_sleeper(void)
{
    pid_t pid = fork();

    if (pid == 0) {
        execlp("sleep", "sleep", "30", (char *)NULL);
        _exit(127);
    }
    return pid;
}

static void write_stat(const char *root, int pid, unsigned long long start)
{
    char dir[512], path[600];
    FILE *f;

    snprintf(dir, sizeof dir, "%s/%d", root, pid);
    if (mkdir(dir, 0700) != 0 && errno != EEXIST) {
        perror(dir);
        return;
    }
    snprintf(path, sizeof path, "%s/stat", dir);
    f = fopen(path, "w");
    if (!f)
        return;
    fprintf(f,
            "%d (victim) S %d 0 0 0 0 0 0 0 0 0 0 0 0 0 20 0 1 0 "
            "%llu 10000000 100 0 0\n", pid, (int)getpid(), start);
    fclose(f);
}

static void signal_tests(void)
{
    char root[] = "/tmp/mtop-proc-XXXXXX";
    char cmd[600];
    pid_t child;
    unsigned long long start;
    int status, before, after;

    if (!mkdtemp(root)) {
        perror("mkdtemp");
        g_failures++;
        return;
    }

    /* Synthetic root: both checks are refused before the real syscall. */
    child = start_sleeper();
    check(child > 0, "signal: start own child");
    if (child > 0) {
        proc_root_set("/proc");
        start = proc_starttime(child);
        write_stat(root, child, start);
        proc_root_set(root);
        errno = 0;
        check(proc_signal_checked(child, start, SIGTERM) == -1 &&
              errno == EPERM, "synthetic root refuses a signal");
        check(waitpid(child, &status, WNOHANG) == 0,
              "synthetic root leaves the child alive");
        errno = 0;
        before = getpriority(PRIO_PROCESS, child);
        errno = 0;
        check(proc_renice_checked(child, start, 10) == -1 &&
              errno == EPERM, "synthetic root refuses setpriority");
        errno = 0;
        after = getpriority(PRIO_PROCESS, child);
        check(before == after, "synthetic root leaves nice unchanged");
        kill(child, SIGKILL);
        waitpid(child, &status, 0);
    }

    /* Real /proc: the starttime still guards against a recycled PID. */
    proc_root_set("/proc");
    child = start_sleeper();
    check(child > 0, "signal: start real child");
    if (child > 0) {
        start = proc_starttime(child);
        errno = 0;
        check(proc_signal_checked(child, start + 1, SIGTERM) == -1 &&
              errno == ESRCH, "wrong starttime is ESRCH");
        check(waitpid(child, &status, WNOHANG) == 0,
              "wrong starttime does not signal");
        check(proc_signal_checked(child, start, SIGTERM) == 0,
              "matching starttime signals the child");
        waitpid(child, &status, 0);
        check(WIFSIGNALED(status) && WTERMSIG(status) == SIGTERM,
              "real child received SIGTERM");
    }

    snprintf(cmd, sizeof cmd, "rm -rf %s", root);
    if (system(cmd) != 0)
        g_failures++;
}

static int near(double a, double b, double eps)
{
    return fabs(a - b) <= eps;
}

static int copy_file(const char *src, const char *dst)
{
    FILE *in = fopen(src, "r"), *out;
    char buf[4096];
    size_t n;
    int ok = 1;

    if (!in)
        return -1;
    out = fopen(dst, "w");
    if (!out) {
        fclose(in);
        return -1;
    }
    while ((n = fread(buf, 1, sizeof buf, in)) > 0)
        if (fwrite(buf, 1, n, out) != n)
            ok = 0;
    fclose(in);
    if (fclose(out) != 0)
        ok = 0;
    return ok ? 0 : -1;
}

static void gpu_tests(void)
{
    char tmp[] = "/tmp/mtop-gpu-XXXXXX";
    char proc[512], cmd[1200], path[600], src[600], dst[600];
    proc_t p, q, plain, off;
    proc_list_t list;
    proc_state_t st;

    if (!mkdtemp(tmp)) {
        perror("mkdtemp");
        g_failures++;
        return;
    }
    snprintf(proc, sizeof proc, "%s/proc", tmp);
    snprintf(cmd, sizeof cmd, "cp -R 'tests/fixtures/gpu/proc' '%s/'", tmp);
    if (system(cmd) != 0) {
        fprintf(stderr, "could not copy the gpu fixture\n");
        g_failures++;
        return;
    }
    proc_root_set(proc);

    /* Frame 1: two fds of the same amdgpu client are one sample. */
    memset(&p, 0, sizeof p);
    check(read_one_proc_ex(4242, &p, PROC_NEED_GPU) == 0,
          "gpu: read the amdgpu client");
    check(p.gpu < 0.0, "gpu: first sample has no percentage yet");
    check(p.gpu_mem == 3145728ULL,
          "gpu: resident vram+gtt, deduplicated by client id");

    memset(&list, 0, sizeof list);
    list.items = &p;
    list.n = 1;
    list.cap = 1;
    proc_state_init(&st);
    proc_state_save(&st, &list);
    st.have_prev = 1;
    st.items[0].gpu_time = mono() - 2.0;

    /* Frame 2: gfx +500 ms over 2 s with capacity 2 = 12.5%; compute
     * +400 ms = 20%; the busiest engine wins. */
    snprintf(src, sizeof src, "tests/fixtures/gpu/frame2/4242/fdinfo/3");
    snprintf(dst, sizeof dst, "%s/4242/fdinfo/3", proc);
    check(copy_file(src, dst) == 0, "gpu: install frame 2");
    snprintf(src, sizeof src, "tests/fixtures/gpu/frame2/4242/fdinfo/4");
    snprintf(dst, sizeof dst, "%s/4242/fdinfo/4", proc);
    (void)copy_file(src, dst);
    memset(&q, 0, sizeof q);
    check(read_one_proc_ex(4242, &q, PROC_NEED_GPU) == 0,
          "gpu: read frame 2");
    list.items = &q;
    compute_proc_pct(&list, &st, 200, 1000000, 2, PROC_NEED_GPU);
    check(near(q.gpu, 20.0, 0.05),
          "gpu: busiest engine percentage with capacity");
    check(q.gpu_mem == 3145728ULL, "gpu: memory still known on frame 2");

    /* xe reports cycles/total-cycles instead of nanoseconds. */
    memset(&p, 0, sizeof p);
    check(read_one_proc_ex(4243, &p, PROC_NEED_GPU) == 0,
          "gpu: read the xe client");
    check(p.gpu_mem == 0, "gpu: resident zero is a known zero");
    list.items = &p;
    proc_state_save(&st, &list);
    st.have_prev = 1;
    st.items[0].gpu_time = mono() - 2.0;
    snprintf(src, sizeof src, "tests/fixtures/gpu/frame2/4243/fdinfo/6");
    snprintf(dst, sizeof dst, "%s/4243/fdinfo/6", proc);
    check(copy_file(src, dst) == 0, "gpu: install xe frame 2");
    memset(&q, 0, sizeof q);
    check(read_one_proc_ex(4243, &q, PROC_NEED_GPU) == 0,
          "gpu: read xe frame 2");
    list.items = &q;
    compute_proc_pct(&list, &st, 200, 1000000, 2, PROC_NEED_GPU);
    check(near(q.gpu, 20.0, 0.05), "gpu: xe cycles/total-cycles percentage");

    /* A DRM-looking fdinfo behind a non-DRM descriptor must not count. */
    memset(&plain, 0, sizeof plain);
    check(read_one_proc_ex(4244, &plain, PROC_NEED_GPU) == 0,
          "gpu: read a non-client");
    check(plain.gpu < 0.0 && plain.gpu_mem == ULLONG_MAX,
          "gpu: non-DRM fd is ignored");

    /* Not requested: the fields stay at their unknown sentinels. */
    memset(&off, 0, sizeof off);
    check(read_one_proc_ex(4242, &off, 0) == 0, "gpu: read without the flag");
    check(off.gpu < 0.0 && off.gpu_mem == ULLONG_MAX,
          "gpu: defaults when PROC_NEED_GPU is not requested");

    proc_state_free(&st);
    snprintf(path, sizeof path, "rm -rf '%s'", tmp);
    if (system(path) != 0) { /* best effort */ }
    proc_root_set("/proc");
}

int main(void)
{
    proc_t p;
    unsigned long long st = 0, a, b, c;

    proc_root_set("tests/fixtures/basic");
    sysconst_init();

    memset(&p, 0, sizeof p);
    check(proc_parse_stat_line("42 (comm)", &p, &a) == -1,
          "stat line ending at ')' is rejected");
    check(proc_parse_statm_line("1 2", &a, &b, &c) == -1,
          "short statm line is rejected");

    errno = 0;
    check(proc_starttime_ex(99999, &st) == -1 && errno == ENOENT,
          "missing process keeps ENOENT");
    errno = 0;
    check(proc_starttime_ex(2, &st) == 0 && errno == 0,
          "existing process starttime");

    check(read_one_proc_ex(2, &p, 0) == 0, "read kthreadd");
    check(p.pid == 2, "pid parsed");
    check(p.ppid == 0, "ppid parsed (field 4)");
    check((p.flags & PROC_F_KTHREAD) != 0, "kthread flag set (field 9)");
    check(p.comm[0] == 'k', "comm still parsed");

    check(read_one_proc_ex(3, &p, 0) == 0, "read ordinary process");
    check(p.ppid == 3, "ordinary ppid parsed");
    check((p.flags & PROC_F_KTHREAD) == 0, "ordinary process is not kthread");
    check(p.nthreads == 1, "nthreads parsed (field 20)");
    check(proc_count_fds(3) == 3, "fd count from <proc-root>/<pid>/fd");
    check(proc_count_fds(9999) == -1, "missing fd directory");

    signal_tests();
    gpu_tests();

    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
