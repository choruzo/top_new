#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64
#include "timeline.h"
#include "canvas.h"
#include "format.h"
#include "glyphs.h"
#include "sysstats.h"
#include "util.h"

#include <endian.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* MTOPTM01: a sequence of fixed-size headers followed by count rows.
 * All numbers are little-endian uint64, percentages in tenths, rates in
 * bytes/s. UINT64_MAX is unknown. Never serialize pointers or proc_t. */
#define MAGIC "MTOPTM01"
#define LIMIT (64u * 1024 * 1024)
enum { CPU, RAM, GPU, DISK, RX, TX, METRICS };
typedef struct {
    uint64_t epoch_ms, elapsed_ms, count, value[METRICS];
} header_t;
typedef struct {
    uint64_t pid, start, cpu, rss, read, write;
    char name[32];
} row_t;
_Static_assert(sizeof(header_t) == 72 && sizeof(row_t) == 80, "record layout");

typedef struct frame {
    struct frame *prev, *next;
    double when;
    off_t offset;
    header_t h;
    row_t *rows;
    int sorted;
} frame_t;

/* Live frames own their rows. Replay indexes just the headers and loads
 * one process list at a time, even for multi-hour recordings. */
static frame_t *first, *last, *cursor;
static FILE *input, *output;
static size_t bytes, scroll;
static int window, sort, failed;
static double due, origin = -1;

static uint64_t number(double x)
{
    return x >= 0 && x < 1e19 ? (uint64_t)(x + .5) : UINT64_MAX;
}

static void append(frame_t *f)
{
    f->prev = last;
    if (last)
        last->next = f;
    else
        first = f;
    last = f;
    bytes += sizeof *f + (input ? 0 : f->h.count * sizeof(row_t));
}

static void drop(void)
{
    frame_t *f = first;
    first = f->next;
    if (first)
        first->prev = NULL;
    else
        last = NULL;
    if (cursor == f) {
        cursor = first;
        scroll = 0;
        due = 0;
    }
    bytes -= sizeof *f + (input ? 0 : f->h.count * sizeof(row_t));
    free(f->rows);
    free(f);
}

int timeline_free(void)
{
    while (first)
        drop();
    if (input)
        fclose(input);
    if (output && fclose(output))
        failed = 1;
    input = output = NULL;
    window = sort = 0;
    due = 0;
    origin = -1;
    scroll = 0;
    return failed;
}

static header_t convert(header_t h)
{
    h.epoch_ms = le64toh(h.epoch_ms);
    h.elapsed_ms = le64toh(h.elapsed_ms);
    h.count = le64toh(h.count);
    for (int i = 0; i < METRICS; i++)
        h.value[i] = le64toh(h.value[i]);
    return h;
}

static int index_file(const char *path)
{
    struct stat st;
    char magic[8];
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return -1;
    input = fdopen(fd, "rb");
    if (!input) {
        close(fd);
        return -1;
    }
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) ||
        fread(magic, 1, 8, input) != 8 || memcmp(magic, MAGIC, 8))
        return -1;
    off_t pos = 8;
    while (pos < st.st_size) {
        header_t h;
        if (bytes + sizeof(frame_t) > LIMIT || fread(&h, sizeof h, 1, input) != 1)
            return -1;
        h = convert(h);
        pos += sizeof h;
        if (pos > st.st_size || h.count > LIMIT / sizeof(row_t) ||
            h.count * sizeof(row_t) > (uint64_t)(st.st_size - pos) ||
            (last && last->h.elapsed_ms > h.elapsed_ms))
            return -1;
        for (int i = CPU; i <= DISK; i++)
            if (h.value[i] != UINT64_MAX && h.value[i] > 1000)
                return -1;
        frame_t *f = calloc(1, sizeof *f);
        if (!f)
            return -1;
        f->h = h;
        f->offset = pos;
        append(f);
        pos += h.count * sizeof(row_t);
        if (fseeko(input, pos, SEEK_SET))
            return -1;
    }
    cursor = first;
    return first ? 0 : -1;
}

int timeline_init(int minutes, const char *record, const char *replay)
{
    failed = 0;
    window = minutes * 60;
    if (replay && index_file(replay)) {
        fprintf(stderr, "mtop: cannot read recording (invalid, incomplete or too large): %s\n", replay);
        timeline_free();
        return -1;
    }
    if (record) {
        int fd = open(record, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd < 0 || !(output = fdopen(fd, "wb")) ||
            fwrite(MAGIC, 1, 8, output) != 8) {
            perror(record);
            if (fd >= 0 && !output)
                close(fd);
            timeline_free();
            return -1;
        }
    }
    return 0;
}

unsigned timeline_needs(void)
{
    return (window || output) && !input ?
        SYS_NEED_DISK | SYS_NEED_NET | SYS_NEED_GPU | PROC_NEED_IO : 0;
}

static void metrics(header_t *h, const snapshot_t *s)
{
    const sysstats_t *ss = s->sys;
    static const char *names[] = {"cpu", "mem", "gpu", NULL, "net.rx", "net.tx"};
    double disk = -1;
    for (int i = 0; i < METRICS; i++) {
        double value;
        if (i == DISK)
            continue;
        h->value[i] = hist_sample(s, ss, hist_find(names[i]), &value)
                      ? number(value * (i < RX ? 10 : 1)) : UINT64_MAX;
    }
    for (int i = 0; i < ss->ndisks; i++)
        if (ss->disks[i].rd_bps >= 0 && ss->disks[i].util > disk)
            disk = ss->disks[i].util;
    h->value[DISK] = number(10 * disk);
}

int timeline_push(const snapshot_t *s, double now)
{
    if (!timeline_needs())
        return 0;
    if (s->nprocs > (LIMIT - sizeof(frame_t)) / sizeof(row_t))
        return -1;
    frame_t *f = calloc(1, sizeof *f);
    if (!f)
        return -1;
    f->rows = calloc(s->nprocs ? s->nprocs : 1, sizeof(row_t));
    if (!f->rows) {
        free(f);
        return -1;
    }
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    if (origin < 0)
        origin = now;
    f->when = now;
    f->h.epoch_ms = (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
    f->h.elapsed_ms = number((now - origin) * 1000);
    f->h.count = s->nprocs;
    metrics(&f->h, s);
    for (size_t i = 0; i < s->nprocs; i++) {
        const proc_t *p = s->procs + i;
        row_t *r = f->rows + i;
        r->pid = htole64(p->pid);
        r->start = htole64(p->starttime);
        r->cpu = htole64(number(10 * p->pcpu));
        r->rss = htole64(p->rss);
        r->read = htole64(number(p->io_rrate));
        r->write = htole64(number(p->io_wrate));
        snprintf(r->name, sizeof r->name, "%.31s", p->comm);
    }
    append(f);
    if (output) {
        header_t h = convert(f->h);
        if (fwrite(&h, sizeof h, 1, output) != 1 ||
            fwrite(f->rows, sizeof(row_t), s->nprocs, output) != s->nprocs ||
            fflush(output))
            return -1;
    }
    while (first && (!window || bytes > LIMIT || now - first->when > window))
        drop();
    return 0;
}

int timeline_recording(void)
{
    return output != NULL;
}

int timeline_active(void)
{
    return cursor != NULL;
}

int timeline_open(void)
{
    cursor = last;
    scroll = 0;
    return timeline_active();
}

static int peak(const frame_t *f)
{
    for (int i = CPU; i <= DISK; i++) {
        uint64_t v = f->h.value[i];
        if (v != UINT64_MAX && v >= 900 &&
            (!f->prev || f->prev->h.value[i] == UINT64_MAX || f->prev->h.value[i] < 900))
            return 1;
    }
    return 0;
}

static void select_frame(frame_t *f)
{
    if (input && cursor && cursor != f) {
        free(cursor->rows);
        cursor->rows = NULL;
    }
    cursor = f;
    scroll = 0;
    due = 0;
}

static void play(double now)
{
    if (cursor->next) {
        double dt = (cursor->next->h.elapsed_ms - cursor->h.elapsed_ms) / 1000.;
        due = now + (dt < .01 ? .01 : dt);
    }
}

double timeline_due(void)
{
    return due;
}

int timeline_tick(double now)
{
    if (!due || now < due)
        return 0;
    if (cursor->next)
        select_frame(cursor->next);
    due = 0;
    play(now);
    return 1;
}

void timeline_key(int key)
{
    frame_t *f = cursor;
    switch (key) {
    case KEY_ESC: case KEY_F(7): case 'q': case KEY_F(10):
        if (input)
            term_request_quit();
        else
            select_frame(NULL);
        return;
    case KEY_LEFT:  if (f->prev) select_frame(f->prev); break;
    case KEY_RIGHT: if (f->next) select_frame(f->next); break;
    case KEY_HOME: select_frame(first); break;
    case KEY_END: select_frame(last); break;
    case '[': case ']':
        while ((f = key == '[' ? f->prev : f->next))
            if (peak(f)) {
                select_frame(f);
                break;
            }
        break;
    case KEY_UP: if (scroll) scroll--; break;
    case KEY_DOWN: scroll++; break;
    case KEY_PGUP: scroll = scroll > 10 ? scroll - 10 : 0; break;
    case KEY_PGDN: scroll += 10; break;
    case 's': sort = (sort + 1) % 4; scroll = 0; break;
    case ' ':
        if (due)
            due = 0;
        else {
            if (input && f == last)
                select_frame(first);
            play(mono());
        }
        break;
    }
}

static uint64_t rank(const row_t *r)
{
    uint64_t v = le64toh(sort == 0 ? r->cpu : sort == 1 ? r->rss :
                         sort == 2 ? r->read : r->write);
    return v == UINT64_MAX ? 0 : v + 1;
}

static int compare(const void *a, const void *b)
{
    uint64_t x = rank(a), y = rank(b);
    if (x != y)
        return x > y ? -1 : 1;
    x = le64toh(((const row_t *)a)->pid);
    y = le64toh(((const row_t *)b)->pid);
    return (x > y) - (x < y);
}

static void timestamp(const frame_t *f, char *buf, size_t n)
{
    time_t t = (time_t)(f->h.epoch_ms / 1000);
    struct tm tm;
    if (!localtime_r(&t, &tm) || !strftime(buf, n, "%Y-%m-%d %H:%M:%S", &tm))
        snprintf(buf, n, "?");
}

static void rate(char *b, uint64_t v)
{
    fmt_rate(b, 16, v == UINT64_MAX ? -1. : (double)v);
}

static void summary(const frame_t *f, char *b, size_t n)
{
    char pct[4][16], rx[16], tx[16];
    for (int i = CPU; i <= DISK; i++) {
        uint64_t v = f->h.value[i];
        if (v == UINT64_MAX)
            strcpy(pct[i], "-");
        else
            snprintf(pct[i], 16, "%.1f%%", v / 10.);
    }
    rate(rx, f->h.value[RX]);
    rate(tx, f->h.value[TX]);
    snprintf(b, n, "CPU %s  RAM %s  GPU %s  DISK %s  RX/s %s  TX/s %s",
             pct[CPU], pct[RAM], pct[GPU], pct[DISK], rx, tx);
}

void timeline_print(void)
{
    for (frame_t *f = first; f; f = f->next) {
        char date[48], line[160];
        timestamp(f, date, sizeof date);
        summary(f, line, sizeof line);
        printf("%s.%03u %c %s  tasks %llu\n", date, (unsigned)(f->h.epoch_ms % 1000),
               peak(f) ? '!' : ' ', line, (unsigned long long)f->h.count);
    }
}

static void chart(int w)
{
    static const char *names[] = {"CPU", "RAM", "GPU", "DISK"};
    /* Center the selection where possible, using the full width near
     * the end of the recording instead of leaving half the graph empty. */
    frame_t *f = cursor;
    int x = 6;
    while (f->next && x < 6 + (w - 6) / 2) {
        f = f->next;
        x++;
    }
    for (x = 7; f->prev && x < w; x++)
        f = f->prev;
    for (int i = 0; i < 4; i++)
        cv_text(0, 2 + i, 5, names[i], theme_style(ROLE_DIM));
    for (x = 6; f && x < w; x++, f = f->next) {
        for (int i = 0; i < 4; i++) {
            uint64_t v = f->h.value[i];
            int role = v == UINT64_MAX ? ROLE_DIM : v >= 900 ? ROLE_CPU_HIGH :
                       v >= 600 ? ROLE_CPU_MID : ROLE_CPU_LOW;
            cv_put(x, 2 + i, v == UINT64_MAX ? '?' : glyph_spark(1 + (int)(v * 7 / 1000)),
                   theme_style(f == cursor ? ROLE_SELECTION : role));
        }
        if (peak(f) || f == cursor)
            cv_put(x, 6, f == cursor ? '^' : '!', theme_style(ROLE_TITLE_FOCUS));
    }
}

static int load_rows(frame_t *f)
{
    if (f->rows)
        return 0;
    size_t count = f->h.count;
    row_t *rows = calloc(count + 1, sizeof *rows);
    if (!rows || fseeko(input, f->offset, SEEK_SET) ||
        fread(rows, sizeof *rows, count, input) != count) {
        free(rows);
        return -1;
    }
    for (size_t i = 0; i < count; i++)
        rows[i].name[sizeof rows[i].name - 1] = 0;
    f->sorted = 0;
    f->rows = rows;
    return 0;
}

void timeline_draw(void)
{
    static const char *order[] = {"CPU", "RSS", "READ", "WRITE"};
    char date[48], line[256];
    frame_t *f = cursor;
    int w = cv_width(), h = cv_height(), y = 2;
    timestamp(f, date, sizeof date);
    snprintf(line, sizeof line, "%s  %s.%03u  %s  %s%.1fs  sort: %s  %llu tasks%s",
             input ? "REPLAY" : "HISTORY", date, (unsigned)(f->h.epoch_ms % 1000),
             due ? "PLAY" : "PAUSED", input ? "+" : "-",
             (input ? f->h.elapsed_ms : last->h.elapsed_ms - f->h.elapsed_ms) / 1000.,
             order[sort], (unsigned long long)f->h.count, output ? "  REC" : "");
    cv_text(0, 0, w, line, theme_style(ROLE_TITLE_FOCUS));
    summary(f, line, sizeof line);
    cv_text(0, 1, w, line, theme_style(ROLE_VALUE));
    if (h >= 13) {
        chart(w);
        y = 7;
    }
    cv_text(0, y++, w, "    PID    CPU%     RSS  READ/s WRITE/s  COMMAND", theme_style(ROLE_COL_HEADER));
    if (load_rows(f)) {
        cv_text(0, y, w, "Recording read error", theme_style(ROLE_ALERT));
        failed = 1;
    } else {
        size_t visible = h > y + 1 ? (size_t)(h - y - 1) : 0;
        if (scroll + visible > f->h.count)
            scroll = f->h.count > visible ? f->h.count - visible : 0;
        if (f->sorted != sort + 1) {
            qsort(f->rows, f->h.count, sizeof(row_t), compare);
            f->sorted = sort + 1;
        }
        for (size_t i = scroll; i < f->h.count && y < h - 1; i++) {
            const row_t *r = f->rows + i;
            char rss[32], rd[16], wr[16];
            fmt_size(rss, sizeof rss, le64toh(r->rss));
            rate(rd, le64toh(r->read));
            rate(wr, le64toh(r->write));
            snprintf(line, sizeof line, "%7llu %7.1f %7s %7s %7s  %s",
                     (unsigned long long)le64toh(r->pid), le64toh(r->cpu) / 10.,
                     rss, rd, wr, r->name);
            cv_text(0, y++, w, line, theme_style(ROLE_DEFAULT));
        }
    }
    snprintf(line, sizeof line, "Esc %s  Left/Right  Space play  [ ] peaks  s sort  Up/Dn scroll  Home/End",
             input ? "quit" : "live");
    cv_text(0, h - 1, w, line, theme_style(ROLE_STATUS));
}
