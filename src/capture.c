#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64
#include "capture.h"
#include "timeline_internal.h"
#include "util.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static FILE *tail;              /* open automatic capture */
static char tail_path[MTOP_PATH_MAX];
static double tail_start, tail_until;
static uint64_t tail_base;
static off_t tail_good;         /* size up to the last complete sample */
static int tail_dir = -1;
static long long tail_others;   /* bytes in the other automatic captures */

/* Create every missing component of path, private to the user. */
static int make_dirs(char *path)
{
    for (char *p = path + 1; ; p++) {
        if (*p && *p != '/')
            continue;
        char c = *p;
        *p = 0;
        int rc = mkdir(path, 0700);
        *p = c;
        if (rc && errno != EEXIST)
            return -1;
        if (!c)
            return 0;
    }
}

static int incident_dir(char *buf, size_t cap)
{
    const char *state = getenv("XDG_STATE_HOME"), *home = getenv("HOME");
    int n;

    /* the XDG specification says to ignore relative paths */
    if (state && *state == '/')
        n = snprintf(buf, cap, "%s/mtop/incidents", state);
    else if (home && *home == '/')
        n = snprintf(buf, cap, "%s/.local/state/mtop/incidents", home);
    else {
        errno = ENOENT;
        return -1;
    }
    if (n < 0 || (size_t)n >= cap) {
        errno = ENAMETOOLONG;
        return -1;
    }
    return make_dirs(buf);
}

/* Exactly the names capture_save() gives to automatic captures:
 * auto-YYYYMMDD-HHMMSS.mtop or auto-YYYYMMDD-HHMMSS-N.mtop. */
static int is_auto(const char *name)
{
    static const char shape[] = "auto-dddddddd-dddddd";
    size_t i;

    for (i = 0; shape[i]; i++)
        if (shape[i] == 'd' ? name[i] < '0' || name[i] > '9' : name[i] != shape[i])
            return 0;
    name += i;
    if (*name == '-' && name[1] >= '1' && name[1] <= '9')
        name += 2;
    return !strcmp(name, ".mtop");
}

/* Delete the oldest automatic captures until one more file of `size` bytes
 * fits in the limits. `active` (may be NULL) is that file when it already
 * exists: it is neither counted nor deleted. Returns the bytes left in the
 * other captures. */
static long long rotate(int dir, off_t size, const char *active)
{
    for (;;) {
        char oldest[NAME_MAX + 1] = "";
        struct timespec when = {0};
        long long total = 0;
        int count = 0, fd = openat(dir, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        DIR *d = fd < 0 ? NULL : fdopendir(fd);
        struct dirent *e;

        if (!d) {
            if (fd >= 0)
                close(fd);
            return CAPTURE_KEEP_BYTES;  /* unknown: do not grow */
        }
        while ((e = readdir(d))) {
            struct stat st;

            if (!is_auto(e->d_name) || (active && !strcmp(e->d_name, active)) ||
                fstatat(dir, e->d_name, &st, AT_SYMLINK_NOFOLLOW) || !S_ISREG(st.st_mode))
                continue;
            count++;
            total += st.st_size;
            if (!*oldest || st.st_mtim.tv_sec < when.tv_sec ||
                (st.st_mtim.tv_sec == when.tv_sec && st.st_mtim.tv_nsec < when.tv_nsec)) {
                snprintf(oldest, sizeof oldest, "%s", e->d_name);
                when = st.st_mtim;
            }
        }
        closedir(d);
        if (!*oldest || (count < CAPTURE_KEEP && total + size <= CAPTURE_KEEP_BYTES) ||
            unlinkat(dir, oldest, 0))
            return total;
    }
}

void capture_close(void)
{
    if (tail)
        fclose(tail);
    tail = NULL;
    if (tail_dir >= 0)
        close(tail_dir);
    tail_dir = -1;
}

int capture_active(void)
{
    return tail != NULL;
}

void capture_push(const frame_t *f, double now)
{
    if (!tail)
        return;
    if (now > tail_until) {
        capture_close();
        return;
    }
    off_t size = tail_good + (off_t)(sizeof(header_t) + f->h.count * sizeof(row_t));
    if (tail_others + size > CAPTURE_KEEP_BYTES)
        tail_others = rotate(tail_dir, size, strrchr(tail_path, '/') + 1);
    if (tail_others + size > CAPTURE_KEEP_BYTES) {
        capture_close();        /* nothing left to delete: end it here */
        return;
    }
    if (timeline_write(tail, f, tail_base) || fflush(tail)) {
        /* keep the complete samples: a cut one makes the file invalid */
        if (ftruncate(fileno(tail), tail_good)) {}
        capture_close();
        return;
    }
    tail_good = size;
}

int capture_save(int automatic, double now, char *path, size_t cap)
{
    const frame_t *f = timeline_first();
    char dir[MTOP_PATH_MAX - 80], name[64], stamp[32];
    time_t t = time(NULL);
    struct tm tm;
    off_t size = 8;
    long long others = 0;
    int dfd, fd = -1;
    FILE *out;

    if (automatic && tail && now <= tail_until) {
        tail_until = now + CAPTURE_AFTER;
        if (tail_until > tail_start + CAPTURE_TAIL_MAX)
            tail_until = tail_start + CAPTURE_TAIL_MAX;
        snprintf(path, cap, "%s", tail_path);
        return 0;
    }
    if (!f) {
        snprintf(path, cap, "no samples in memory (is history off?)");
        return -1;
    }
    if (incident_dir(dir, sizeof dir) ||
        (dfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC)) < 0) {
        snprintf(path, cap, "capture directory: %s", strerror(errno));
        return -1;
    }
    for (const frame_t *p = f; p; p = p->next)
        size += sizeof(header_t) + p->h.count * sizeof(row_t);
    if (automatic) {
        capture_close();
        others = rotate(dfd, size, NULL);
    }
    if (!localtime_r(&t, &tm) || !strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &tm))
        snprintf(stamp, sizeof stamp, "00000000-000000");
    for (int i = 0; i < 10 && fd < 0; i++) {
        char suffix[8] = "";

        if (i)
            snprintf(suffix, sizeof suffix, "-%d", i);
        snprintf(name, sizeof name, "%s-%s%s.mtop", automatic ? "auto" : "snap", stamp, suffix);
        fd = openat(dfd, name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd < 0 && errno != EEXIST)
            break;
    }
    out = fd < 0 ? NULL : fdopen(fd, "wb");
    if (!out) {
        snprintf(path, cap, "capture file: %s", strerror(errno));
        if (fd >= 0) {
            close(fd);
            unlinkat(dfd, name, 0);
        }
        close(dfd);
        return -1;
    }
    int bad = fwrite(TIMELINE_MAGIC, 1, 8, out) != 8;
    uint64_t base = f->h.elapsed_ms;
    for (; f && !bad; f = f->next)
        bad = timeline_write(out, f, base);
    if (bad || fflush(out)) {
        snprintf(path, cap, "capture write: %s", strerror(errno));
        fclose(out);
        unlinkat(dfd, name, 0);
        close(dfd);
        return -1;
    }
    if (!automatic) {
        close(dfd);
        if (fclose(out)) {
            snprintf(path, cap, "capture write: %s", strerror(errno));
            return -1;
        }
        snprintf(path, cap, "%s/%s", dir, name);
        return 0;
    }
    snprintf(tail_path, sizeof tail_path, "%s/%s", dir, name);
    snprintf(path, cap, "%s", tail_path);
    tail = out;
    tail_dir = dfd;
    tail_others = others;
    tail_start = now;
    tail_until = now + CAPTURE_AFTER;
    tail_base = base;
    tail_good = size;
    return 0;
}
