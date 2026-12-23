/* Launched tests, bounded headless guards and authenticated state files. */
#define _GNU_SOURCE
#include "guard_internal.h"
#include "sigtab.h"
#include "util.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int child_pid, child_status = -1, child_reported;
static unsigned long long child_start;
static double child_at, peak_cpu;
static unsigned long long peak_rss;
static char child_name[128], child_log[MTOP_PATH_MAX];
static char state_dir[MTOP_PATH_MAX - 32], detached_file[64];
static double detached_started, detached_ttl;
static volatile sig_atomic_t caught;

void guard_bg_reset(void)
{
    child_pid = child_reported = 0; child_status = -1; child_start = 0;
    child_at = peak_cpu = 0; peak_rss = 0;
    child_name[0] = child_log[0] = detached_file[0] = state_dir[0] = 0;
}
static int state_fd(void)
{
    struct stat st; const char *runtime = getenv("XDG_RUNTIME_DIR"); int n, fd;
    if (runtime && *runtime) n = snprintf(state_dir, sizeof state_dir, "%s/mtop", runtime);
    else n = snprintf(state_dir, sizeof state_dir, "/tmp/mtop-%lu", (unsigned long)getuid());
    if (n < 0 || (size_t)n >= sizeof state_dir) { errno = ENAMETOOLONG; return -1; }
    if (mkdir(state_dir, 0700) && errno != EEXIST) return -1;
    fd = open(state_dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return -1;
    if (fstat(fd, &st) || st.st_uid != getuid() || (st.st_mode & 0022)) {
        close(fd); errno = EPERM; return -1;
    }
    if (fd < 3) {
        int moved = fcntl(fd, F_DUPFD_CLOEXEC, 3);
        close(fd); fd = moved;
    }
    return fd;
}
const char *guard_state_dir(void)
{
    int fd = state_fd();
    if (fd < 0) return "";
    close(fd); return state_dir;
}
static int private_pipe(int fds[2])
{
    if (pipe2(fds, O_CLOEXEC)) return -1;
    for (int i = 0; i < 2; i++) if (fds[i] < 3) {
        int moved = fcntl(fds[i], F_DUPFD_CLOEXEC, 3);
        if (moved < 0) { int saved = errno; close(fds[0]); close(fds[1]); errno = saved; return -1; }
        close(fds[i]); fds[i] = moved;
    }
    return 0;
}
static void pipe_int(int fd, int value)
{
    ssize_t n;
    do { n = write(fd, &value, sizeof value); } while (n < 0 && errno == EINTR);
}
static void error_text(char *err, size_t cap, const char *prefix)
{
    int saved = errno;
    if (cap) snprintf(err, cap, "%s%s%s", prefix, *prefix ? ": " : "", strerror(saved));
}
int guard_spawn(char *const argv[], char *err, size_t cap)
{
    int pipefd[2], dir, pid, failure = 0; ssize_t got;
    if (!argv || !argv[0] || !argv[0][0]) { if (cap) snprintf(err, cap, "empty command"); return -1; }
    if (child_pid && child_status < 0) { if (cap) snprintf(err, cap, "a test is already running"); return -1; }
    dir = state_fd();
    if (dir < 0) { error_text(err, cap, "state directory"); return -1; }
    if (private_pipe(pipefd)) { close(dir); error_text(err, cap, "pipe"); return -1; }
    child_at = mono();
    pid = fork();
    if (pid < 0) { error_text(err, cap, "fork"); close(dir); close(pipefd[0]); close(pipefd[1]); return -1; }
    if (!pid) {
        char filename[64]; int fd;
        close(pipefd[0]);
        /* Never inherit the parent's PSI trigger descriptors. */
        guard_close_triggers();
        if (setpgid(0, 0)) goto failed;
        fd = open("/dev/null", O_RDONLY);
        if (fd < 0) goto failed;
        if (dup2(fd, STDIN_FILENO) < 0) goto failed;
        if (fd > 2) close(fd);
        snprintf(filename, sizeof filename, "%d.log", getpid());
        fd = openat(dir, filename, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd < 0 && errno == EEXIST) {
            struct stat st;
            fd = openat(dir, filename, O_WRONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
            if (fd < 0) goto failed;
            if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_uid != getuid() || st.st_nlink != 1 || (st.st_mode & 0077)) {
                errno = EPERM; goto failed;
            }
            if (ftruncate(fd, 0)) goto failed;
        }
        if (fd < 0) goto failed;
        if (dup2(fd, STDOUT_FILENO) < 0 || dup2(fd, STDERR_FILENO) < 0) goto failed;
        if (fd > 2) close(fd);
        close(dir); execvp(argv[0], argv);
failed:
        failure = errno; pipe_int(pipefd[1], failure); _exit(127);
    }
    close(dir); close(pipefd[1]); setpgid(pid, pid);
    do { got = read(pipefd[0], &failure, sizeof failure); } while (got < 0 && errno == EINTR);
    close(pipefd[0]);
    if (got != 0) {
        if (got > 0) errno = failure; else failure = errno;
        error_text(err, cap, "");
        /* The error pipe is written immediately before _exit. */
        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
        return -1;
    }
    child_pid = pid; child_status = -1; child_reported = 0;
    peak_cpu = 0; peak_rss = 0; child_start = proc_starttime(pid);
    {
        /* the summary line names the command, not its whole path */
        const char *base = strrchr(argv[0], '/');

        snprintf(child_name, sizeof child_name, "%s", base ? base + 1 : argv[0]);
    }
    snprintf(child_log, sizeof child_log, "%s/%d.log", state_dir, pid);
    return pid;
}
int guard_child_pid(void) { return child_pid; }
const char *guard_child_log(void) { return child_log; }
void guard_child_sample(const proc_t *p)
{
    if (p->pid != child_pid || p->starttime != child_start) return;
    if (p->rss > peak_rss) peak_rss = p->rss;
    if (p->pcpu > peak_cpu) peak_cpu = p->pcpu;
}
int guard_child_status(void) { return child_status; }
int guard_child_reaped(char *buf, size_t n)
{
    int status, fired = 0; guard_info_t info; pid_t rc;
    if (!child_pid || child_reported) return 0;
    rc = waitpid(child_pid, &status, WNOHANG);
    if (rc <= 0) return 0;
    child_status = WIFEXITED(status) ? WEXITSTATUS(status) : WIFSIGNALED(status) ? 128 + WTERMSIG(status) : 1;
    child_reported = 1;
    for (int i = 0; i < guard_count(); i++) if (!guard_info(i, &info)) fired += info.fired;
    if (n) {
        char how[48];

        if (WIFSIGNALED(status)) {
            const char *sn = sig_name(WTERMSIG(status));

            if (sn)
                snprintf(how, sizeof how, "was killed by SIG%s", sn);
            else
                snprintf(how, sizeof how, "was killed by signal %d", WTERMSIG(status));
        } else {
            snprintf(how, sizeof how, "exited with status %d", child_status);
        }
        snprintf(buf, n, "%.80s %s after %.1fs; peak rss %.1fM, peak cpu %.0f%%; rules fired: %d",
                 child_name, how, mono() - child_at, (double)peak_rss / (1024*1024), peak_cpu, fired);
        guard_json_plain("child_exit", buf);
    }
    return 1;
}
static void interrupted(int sig) { caught = sig; }
static char state_buffer[65536];
static int state_append(size_t *used, const char *fmt, ...)
{
    va_list ap; int n;
    va_start(ap, fmt); n = vsnprintf(state_buffer + *used, sizeof state_buffer - *used, fmt, ap); va_end(ap);
    if (n < 0 || (size_t)n >= sizeof state_buffer - *used) return -1;
    *used += (size_t)n; return 0;
}
static int write_state(void)
{
    int dir = state_fd(), fd, rc = 0; char tmp[64]; guard_info_t info; size_t used = 0, sent = 0;
    if (dir < 0) return -1;
    rc |= state_append(&used, "pid=%d\nstarttime=%llu\nstarted=%.3f\nttl=%.3f\ndry_run=%d\ninterval=%.9g\n", getpid(),
                       proc_starttime(getpid()), detached_started, detached_ttl, guard_dry_run(), guard_interval());
    for (int i = 0; i < guard_count(); i++) if (!guard_info(i, &info)) rc |= state_append(&used, "rule=%s\n", info.text);
    for (int i = 0; i < guard_log_count(); i++) rc |= state_append(&used, "log=%s\n", guard_log_line(i));
    if (rc) { close(dir); errno = EOVERFLOW; return -1; }
    snprintf(tmp, sizeof tmp, "%d.tmp", getpid());
    unlinkat(dir, tmp, 0);
    fd = openat(dir, tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) { close(dir); return -1; }
    while (sent < used) {
        ssize_t n = write(fd, state_buffer + sent, used - sent);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { rc = -1; break; }
        sent += (size_t)n;
    }
    if (close(fd)) rc = -1;
    if (!rc && renameat(dir, tmp, dir, detached_file)) rc = -1;
    if (rc) unlinkat(dir, tmp, 0);
    close(dir); return rc;
}
static guard_sampler_fn sampler;
void guard_set_sampler(guard_sampler_fn fn) { sampler = fn; }
int guard_run_headless(double ttl)
{
    struct sigaction sa, oldint, oldterm;
    sigset_t interrupts, oldmask;
    double start = mono(); int result = 0; char line[GUARD_LINE_MAX];
    if (!isfinite(ttl) || ttl <= 0) ttl = GUARD_TTL_DEFAULT;
    memset(&sa, 0, sizeof sa); sa.sa_handler = interrupted; sigemptyset(&sa.sa_mask);
    caught = 0; sigaction(SIGINT, &sa, &oldint); sigaction(SIGTERM, &sa, &oldterm);
    sigemptyset(&interrupts); sigaddset(&interrupts, SIGINT); sigaddset(&interrupts, SIGTERM);
    sigprocmask(SIG_UNBLOCK, &interrupts, &oldmask);
    for (;;) {
        double now = mono();
        if (caught) { result = 128 + caught; break; }
        if (now - start >= ttl) { guard_log("guard TTL expired after %.1fs", ttl); break; }
        double sample = sampler ? sampler(now) : 0;
        double next = guard_tick(now);
        while (guard_take_event(line, sizeof line)) fprintf(stderr, "%s\n", line);
        if (guard_child_reaped(line, sizeof line)) {
            guard_log("%s", line); result = guard_child_status(); break;
        }
        if (!child_pid && guard_alive()) { guard_log("all matched processes exited"); break; }
        if (detached_file[0] && write_state()) { result = 1; break; }
        now = mono();
        double delay = next > 0 ? next - now : guard_interval();
        if (sample > 0 && delay > sample - now) delay = sample - now;
        if (delay > start + ttl - now) delay = start + ttl - now;
        int ms = delay > 0 ? (int)(delay * 1000) + 1 : 0;
        {
            /* Wait for the next interval or a kernel PSI trigger. */
            struct pollfd pfd[GUARD_RULES_MAX];
            int fds[GUARD_RULES_MAX];
            int n = guard_poll_fds(fds, GUARD_RULES_MAX), pr;

            for (int i = 0; i < n; i++) {
                pfd[i].fd = fds[i];
                pfd[i].events = POLLPRI;
                pfd[i].revents = 0;
            }
            pr = poll(n ? pfd : NULL, (nfds_t)n, ms);
            if (pr > 0)
                guard_kick();
        }
    }
    while (guard_take_event(line, sizeof line)) fprintf(stderr, "%s\n", line);
    sigprocmask(SIG_BLOCK, &interrupts, NULL);
    sigaction(SIGINT, &oldint, NULL); sigaction(SIGTERM, &oldterm, NULL);
    sigprocmask(SIG_SETMASK, &oldmask, NULL);
    return result;
}
int guard_detach(double ttl, char *err, size_t cap)
{
    int dir, pipes[2], pid, ready = 0; ssize_t n;
    sigset_t interrupts, oldmask;
    if (!guard_count()) { if (cap) snprintf(err, cap, "no rules to detach"); return -1; }
    if (child_pid && child_status < 0) {
        if (cap) snprintf(err, cap, "cannot detach while a launched test is running");
        return -1;
    }
    if (!isfinite(ttl) || ttl <= 0) { if (cap) snprintf(err, cap, "detach requires a positive TTL"); return -1; }
    dir = state_fd();
    if (dir < 0) { error_text(err, cap, "state directory"); return -1; }
    if (private_pipe(pipes)) { close(dir); error_text(err, cap, "pipe"); return -1; }
    /* A stop sent immediately after the handshake must reach our handler. */
    sigemptyset(&interrupts); sigaddset(&interrupts, SIGINT); sigaddset(&interrupts, SIGTERM);
    sigprocmask(SIG_BLOCK, &interrupts, &oldmask);
    pid = fork();
    if (pid != 0) sigprocmask(SIG_SETMASK, &oldmask, NULL);
    if (pid < 0) { error_text(err, cap, "fork"); close(dir); close(pipes[0]); close(pipes[1]); return -1; }
    if (!pid) {
        int nullfd, result, grand;

        close(pipes[0]);
        /*
         * Double fork: the intermediate child exits at once (the parent
         * reaps it), so the guard is reparented away from mtop and cannot
         * stay a zombie until mtop exits. The guard reports its pid over
         * the pipe, which keeps the returned pid correct.
         */
        grand = fork();
        if (grand < 0) {
            ready = errno ? errno : EIO;
            pipe_int(pipes[1], -ready); _exit(1);
        }
        if (grand > 0)
            _exit(0);
        if (setsid() < 0) goto detach_failed;
        nullfd = open("/dev/null", O_RDWR);
        if (nullfd < 0) goto detach_failed;
        if (dup2(nullfd, 0) < 0 || dup2(nullfd, 1) < 0 || dup2(nullfd, 2) < 0) goto detach_failed;
        if (nullfd > 2) close(nullfd);
        /* Exec helpers belong to the original parent, never to this fork. */
        guard_bg_reset(); guard_after_fork(); guard_protect(getpid());
        detached_started = (double)time(NULL); detached_ttl = ttl;
        snprintf(detached_file, sizeof detached_file, "%d.guard", getpid());
        /* A JSON log that was active at detach time is redirected next to
         * the state file as "<state file>.jsonl"; it is kept after exit. */
        if (guard_json_active()) {
            char jname[80]; int jfd;

            snprintf(jname, sizeof jname, "%s.jsonl", detached_file);
            jfd = openat(dir, jname,
                         O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC,
                         0600);
            if (jfd >= 0) {
                FILE *jf = fdopen(jfd, "a");

                if (jf)
                    guard_set_json_log(jf);
                else
                    close(jfd);
            }
        }
        if (write_state()) goto detach_failed;
        ready = getpid();
        pipe_int(pipes[1], ready); close(pipes[1]);
        result = guard_run_headless(ttl);
        unlinkat(dir, detached_file, 0); close(dir); _exit(result);
detach_failed:
        ready = errno ? errno : EIO;
        pipe_int(pipes[1], -ready); _exit(1);
    }
    close(dir); close(pipes[1]);
    do { n = read(pipes[0], &ready, sizeof ready); } while (n < 0 && errno == EINTR);
    close(pipes[0]);
    /* Reap the intermediate child now; the guard itself is no longer ours. */
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
    if (n != sizeof ready || ready <= 0) {
        errno = (n == sizeof ready && ready < 0) ? -ready : EIO;
        error_text(err, cap, "detach");
        return -1;
    }
    guard_clear(); return ready;
}

/* State files are only hints. Both the identity and the executable must
 * still match before a remote process is exposed or signalled. */
/*
 * Positive answer only when /proc says the identity is really gone (ENOENT
 * or a different starttime). A synthetic root or an unreadable entry is
 * "unknown", not "dead": its state file must survive.
 */
static int identity_dead(int pid, unsigned long long starttime)
{
    char path[64]; struct stat st; unsigned long long now;

    if (pid <= 1 || !proc_root_is_procfs() || !starttime)
        return -1;
    snprintf(path, sizeof path, "/proc/%d", pid);
    if (stat(path, &st))
        return errno == ENOENT ? 1 : -1;
    now = proc_starttime(pid);
    if (!now)
        return -1;
    return now != starttime;
}
static int same_executable(int pid, unsigned long long starttime)
{
    char path[64], executable[MTOP_PATH_MAX]; struct stat ours, theirs, owner;
    if (guard_pid_protected(pid) || !starttime || !proc_root_is_procfs() || proc_starttime(pid) != starttime) return 0;
    snprintf(path, sizeof path, "/proc/%d", pid);
    if (stat(path, &owner) || owner.st_uid != getuid()) return 0;
    snprintf(path, sizeof path, "/proc/%d/exe", pid);
    if (stat("/proc/self/exe", &ours) || stat(path, &theirs)) return 0;
    if (ours.st_dev == theirs.st_dev && ours.st_ino == theirs.st_ino) return 1;
    /* A rebuild or upgrade replaces the inode while a detached guard is
     * still alive. Recognise the canonical binaries as well, requiring
     * both the executable basename and comm, not comm alone. */
    ssize_t n = readlink(path, executable, sizeof executable - 1);
    if (n <= 0 || (size_t)n >= sizeof executable - 1) return 0;
    executable[n] = 0;
    static const char deleted[] = " (deleted)";
    if ((size_t)n >= sizeof deleted - 1 && !strcmp(executable + n - (sizeof deleted - 1), deleted))
        executable[n - (sizeof deleted - 1)] = 0;
    const char *name = strrchr(executable, '/'); name = name ? name + 1 : executable;
    if (strcmp(name, "mtop") && strcmp(name, "mtop-debug")) return 0;
    proc_t p;
    return !read_one_proc_ex(pid, &p, 0) && p.starttime == starttime && !strcmp(p.comm, name) && !(p.flags & PROC_F_KTHREAD);
}
typedef struct { guard_remote_t remote; unsigned long long start; int dry_run; double interval; } state_t;
static int read_state(int dir, int pid, state_t *out)
{
    char name[64], line[GUARD_TEXT_MAX + 32]; struct stat st; int fd, filepid = 0; FILE *f;
    memset(out, 0, sizeof *out);
    snprintf(name, sizeof name, "%d.guard", pid);
    fd = openat(dir, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -1;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_uid != getuid() || (st.st_mode & 0077) || st.st_size > 65536) {
        close(fd); errno = EPERM; return -1;
    }
    f = fdopen(fd, "r"); if (!f) { close(fd); return -1; }
    while (fgets(line, sizeof line, f)) {
        size_t len = strlen(line);
        if (len && line[len-1] == '\n') line[--len] = 0;
        else if (!feof(f)) { fclose(f); errno = EINVAL; return -1; }
        if (!strncmp(line, "pid=", 4)) filepid = atoi(line + 4);
        else if (!strncmp(line, "starttime=", 10)) out->start = strtoull(line + 10, NULL, 10);
        else if (!strncmp(line, "started=", 8)) out->remote.started = strtod(line + 8, NULL);
        else if (!strncmp(line, "ttl=", 4)) out->remote.ttl = strtod(line + 4, NULL);
        else if (!strncmp(line, "dry_run=", 8)) out->dry_run = atoi(line + 8) != 0;
        else if (!strncmp(line, "interval=", 9)) out->interval = strtod(line + 9, NULL);
        else if (!strncmp(line, "rule=", 5) && out->remote.nrules < GUARD_RULES_MAX && strlen(line+5) < GUARD_TEXT_MAX)
            strcpy(out->remote.rules[out->remote.nrules++], line + 5);
        else if (!strncmp(line, "log=", 4)) snprintf(out->remote.last_log, sizeof out->remote.last_log, "%.*s", GUARD_LINE_MAX - 1, line + 4);
    }
    int failed = ferror(f); fclose(f);
    if (failed || filepid != pid) { errno = EINVAL; return -1; }
    {
        int dead = identity_dead(pid, out->start);

        if (dead > 0) { errno = ESRCH; return -1; }
        if (dead < 0 || !same_executable(pid, out->start)) {
            /* Cannot prove it dead, or it is alive but not our guard:
             * hide the entry and keep the file for a later, definitive
             * check (a renamed binary must not lose its state). */
            errno = EPERM;
            return -1;
        }
    }
    out->remote.pid = pid; return 0;
}
int guard_remote_list(guard_remote_t *out, int max)
{
    int fd = state_fd(), count = 0; DIR *dir; struct dirent *entry;
    if (fd < 0) return 0;
    dir = fdopendir(fd); if (!dir) { close(fd); return 0; }
    while ((entry = readdir(dir))) {
        int pid; char tail; state_t s;
        if (sscanf(entry->d_name, "%d.guard%c", &pid, &tail) != 1 || pid <= 1) continue;
        /* Require the exact generated name (sscanf alone also accepts N.foo). */
        char expected[64]; snprintf(expected, sizeof expected, "%d.guard", pid);
        if (strcmp(entry->d_name, expected)) continue;
        if (read_state(fd, pid, &s)) { if (errno == ESRCH) unlinkat(fd, entry->d_name, 0); continue; }
        if (count < max && out) out[count++] = s.remote;
    }
    closedir(dir); return count;
}
int guard_remote_stop(int pid, char *err, size_t cap)
{
    int dir = state_fd(); state_t s;
    if (dir < 0) { error_text(err, cap, "state directory"); return -1; }
    int rc = read_state(dir, pid, &s); close(dir);
    if (rc) { error_text(err, cap, "guard identity"); return -1; }
    rc = proc_signal_checked(pid, s.start, SIGTERM);
    if (rc) error_text(err, cap, "stop guard");
    return rc;
}
int guard_remote_attach(int pid, char *err, size_t cap)
{
    int dir = state_fd(); state_t s;
    if (dir < 0) { error_text(err, cap, "state directory"); return -1; }
    int rc = read_state(dir, pid, &s); close(dir);
    if (rc) { error_text(err, cap, "guard identity"); return -1; }
    if (guard_count() + s.remote.nrules > GUARD_RULES_MAX) { if (cap) snprintf(err, cap, "too many rules to attach"); return -1; }
    for (int i = 0; i < s.remote.nrules; i++) if (guard_check(s.remote.rules[i], err, cap)) return -1;
    if (guard_remote_stop(pid, err, cap)) return -1;
    int before = guard_count();
    for (int i = 0; i < s.remote.nrules; i++) if (guard_add(s.remote.rules[i], err, cap) < 0) {
        while (guard_count() > before) guard_remove(guard_count()-1);
        return -1;
    }
    /* Preserve dry-run when bringing a detached guard back. */
    if (s.dry_run) guard_set_dry_run(1);
    guard_set_interval(s.interval); return 0;
}
