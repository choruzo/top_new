#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64
#include "timeline.h"
#include "timeline_internal.h"
#include "diagnosis.h"
#include "canvas.h"
#include "capture.h"
#include "format.h"
#include "glyphs.h"
#include "output.h"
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

/* MTOPTM02 extends MTOPTM01 with three PSI values at the end of each
 * header. Both formats use a sequence of fixed-size headers followed by count rows.
 * All numbers are little-endian uint64, percentages in tenths, rates in
 * bytes/s. UINT64_MAX is unknown. Never serialize pointers or proc_t. */
#define LIMIT (64u * 1024 * 1024)
/* Live frames own their rows. Replay indexes just the headers and loads
 * one process list at a time, even for multi-hour recordings. */
static frame_t *first, *last, *cursor;
static FILE *input, *output;
static size_t bytes, scroll;
static int window, sort, failed;
static int health, follow;
static diagnosis_t current;
static const char *chosen;      /* rule of the selected alert (F8) */
static uint64_t marked_pid, marked_start;   /* highlighted in F7 */
static char note[256];          /* shown until the next key */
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

frame_t *timeline_first(void)
{
    return first;
}

void timeline_after_fork(void)
{
    /* both are flushed after every sample, so closing writes nothing */
    if (output)
        fclose(output);
    output = NULL;
    capture_close();
}

int timeline_free(void)
{
    capture_close();
    while (first)
        drop();
    if (input)
        fclose(input);
    if (output && fclose(output))
        failed = 1;
    input = output = NULL;
    window = sort = health = follow = 0;
    chosen = NULL;
    marked_pid = 0;
    *note = 0;
    current = (diagnosis_t){0};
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
        fread(magic, 1, 8, input) != 8 ||
        (memcmp(magic, TIMELINE_MAGIC, 8) && memcmp(magic, "MTOPTM01", 8)))
        return -1;
    size_t size = magic[7] == '1' ? 72 : sizeof(header_t);
    off_t pos = 8;
    while (pos < st.st_size) {
        header_t h;
        memset(&h, 0xff, sizeof h);  /* v1.2 has no pressure data */
        if (bytes + sizeof(frame_t) > LIMIT || fread(&h, size, 1, input) != 1)
            return -1;
        h = convert(h);
        pos += size;
        if (pos > st.st_size || h.count > LIMIT / sizeof(row_t) ||
            h.count * sizeof(row_t) > (uint64_t)(st.st_size - pos) ||
            (last && last->h.elapsed_ms > h.elapsed_ms))
            return -1;
        for (int i = CPU; i < METRICS; i++)
            if (i != RX && i != TX && h.value[i] != UINT64_MAX && h.value[i] > 1000)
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
            fwrite(TIMELINE_MAGIC, 1, 8, output) != 8) {
            perror(record);
            if (fd >= 0 && !output)
                close(fd);
            timeline_free();
            return -1;
        }
    }
    return 0;
}

int timeline_write(FILE *out, const frame_t *f, uint64_t base)
{
    header_t h = f->h;
    h.elapsed_ms -= base;
    h = convert(h);
    return fwrite(&h, sizeof h, 1, out) == 1 &&
           fwrite(f->rows, sizeof(row_t), f->h.count, out) == f->h.count ? 0 : -1;
}

unsigned timeline_needs(void)
{
    return (window || output) && !input ?
        SYS_NEED_DISK | SYS_NEED_NET | SYS_NEED_GPU | SYS_NEED_PSI | PROC_NEED_IO : 0;
}

static void metrics(header_t *h, const snapshot_t *s)
{
    const sysstats_t *ss = s->sys;
    static const char *names[] = {"cpu", "mem", "gpu", NULL, "net.rx", "net.tx",
                                  "psi.cpu", "psi.mem", "psi.io"};
    double disk = -1;
    for (int i = 0; i < METRICS; i++) {
        double value;
        if (i == DISK)
            continue;
        h->value[i] = hist_sample(s, ss, hist_find(names[i]), &value)
                      ? number(value * (i == RX || i == TX ? 1 : 10)) : UINT64_MAX;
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
    if (output && (timeline_write(output, f, 0) || fflush(output)))
        return -1;
    capture_push(f, now);
    if (follow)
        cursor = last;
    while (first && (!window || bytes > LIMIT || now - first->when > window))
        drop();
    if (last)
        diagnose(last, &current);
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

int timeline_alerts(void)
{
    return current.count;
}

int timeline_health(void)
{
    if (!timeline_open())
        return 0;
    follow = health = 1;
    return 1;
}

int timeline_open(void)
{
    health = follow = 0;
    marked_pid = 0;
    *note = 0;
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
    follow = 0;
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

static void sort_rows(frame_t *f)
{
    if (f->sorted != sort + 1) {
        qsort(f->rows, f->h.count, sizeof(row_t), compare);
        f->sorted = sort + 1;
    }
}

static int is_marked(const row_t *r)
{
    return marked_pid && le64toh(r->pid) == marked_pid && le64toh(r->start) == marked_start;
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

void timeline_release_rows(frame_t *f)
{
    if (input && f != cursor) {
        free(f->rows);
        f->rows = NULL;
    }
}

int timeline_load_rows(frame_t *f)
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

static void report_for(frame_t *f, diagnosis_t *d)
{
    if (!input && f == last)
        *d = current;
    else
        diagnose(f, d);
    if (d->incomplete)
        failed = 1;
}

void timeline_close(void)
{
    if (!input) {
        select_frame(NULL);
        health = 0;
    }
}

void timeline_locate(int pid, unsigned long long start)
{
    frame_t *f = cursor;

    follow = health = 0;
    scroll = 0;
    marked_pid = (uint64_t)pid;
    marked_start = start;
    if (!f || timeline_load_rows(f))
        return;
    sort_rows(f);
    for (size_t i = 0; i < f->h.count; i++)
        if (is_marked(f->rows + i))
            scroll = i > 3 ? i - 3 : 0;
}

/* A rule that would notice this alert again. Returns 0 if none can. */
static int alert_rule(const finding_t *item, char *b, size_t n)
{
    unsigned long long secs = diagnosis_limit[DIAG_SECONDS], pid = item->pid;
    double mib = 1024. * 1024;

    switch (item->metric) {
    case CPU:
        if (!pid)
            return 0;
        snprintf(b, n, "pid:%llu cpu > %.0f%% for %llus -> snapshot", pid,
                 item->usage * .8 < 1 ? 1. : item->usage * .8, secs);
        return 1;
    case DISK:
        if (!pid)
            return 0;
        snprintf(b, n, "pid:%llu io > %.0fM/s for %llus -> snapshot", pid,
                 item->usage * .5 < mib ? 1. : item->usage * .5 / mib, secs);
        return 1;
    case RAM:
        snprintf(b, n, "system memavail < %.0f%% for %llus -> snapshot",
                 item->limit > 99 ? 1. : 100 - item->limit, secs);
        return 1;
    case DIAG_RSS_GROWTH:
        snprintf(b, n, "pid:%llu rss > %.0fM for 5s -> snapshot", pid, item->usage * 1.25 / mib);
        return 1;
    case PSI_CPU: case PSI_MEM: case PSI_IO:
        snprintf(b, n, "system psi.%s > %g for %llus -> snapshot", item->rule + 4, item->limit, secs);
        return 1;
    }
    return 0;
}

/* There is one finding per rule, so the rule identifies the selection even
 * when other alerts come and go. */
static int chosen_index(const diagnosis_t *d)
{
    for (int i = 0; i < d->count; i++)
        if (chosen && !strcmp(d->items[i].rule, chosen))
            return i;
    return 0;
}

/* Keys that act on the selected alert. Returns 1 if req was filled. */
static int alert_key(int key, timeline_request_t *req)
{
    int step = key == KEY_UP ? -1 : key == KEY_DOWN ? 1 : key == KEY_PGUP ? -10 :
               key == KEY_PGDN ? 10 : 0;
    diagnosis_t d;
    const finding_t *item;
    int i;

    if (!step && key != '\r' && key != '\n' && key != 'R')
        return 0;
    report_for(cursor, &d);
    if (!d.count)
        return 0;
    i = chosen_index(&d) + step;
    item = d.items + (i < 0 ? 0 : i >= d.count ? d.count - 1 : i);
    if (step) {
        chosen = item->rule;
        return 0;
    }
    req->pid = (int)item->pid;
    req->start = item->start;
    if (key == 'R') {
        if (input)
            snprintf(note, sizeof note, "Rules need a live session");
        else if (!alert_rule(item, req->rule, sizeof req->rule))
            snprintf(note, sizeof note, "No rule can watch this alert");
        else
            return 1;
        return 0;
    }
    sort = item->metric == RAM || item->metric == DIAG_RSS_GROWTH ? 1 :
           item->metric == DISK ? 2 : 0;
    if (item->pid && !input)
        return 1;
    timeline_locate(req->pid, req->start);
    return 0;
}

int timeline_key(int key, timeline_request_t *req)
{
    frame_t *f = cursor;
    *note = 0;
    if (health && alert_key(key, req))
        return key == 'R' ? TIMELINE_RULE : TIMELINE_PROCESS;
    switch (key) {
    case KEY_F(8):
        if (follow)
            select_frame(NULL);
        health = !health;
        scroll = 0;
        marked_pid = 0;
        break;
    case KEY_F(7):
        if (health) {
            follow = health = 0;
            scroll = 0;
            break;
        }
        /* fall through */
    case KEY_ESC: case 'q': case KEY_F(10):
        if (input)
            term_request_quit();
        else
            timeline_close();
        break;
    case KEY_LEFT:  if (f->prev) select_frame(f->prev); break;
    case KEY_RIGHT: if (f->next) select_frame(f->next); break;
    case KEY_HOME: select_frame(first); break;
    case KEY_END: select_frame(last); follow = health && !input; break;
    case '[': case ']':
        while ((f = key == '[' ? f->prev : f->next))
            if (peak(f)) {
                select_frame(f);
                break;
            }
        break;
    case 'w':
        if (input)
            snprintf(note, sizeof note, "This is already a recording");
        else {
            char path[4096];
            int rc = capture_save(0, mono(), path, sizeof path);
            char *file = rc ? NULL : strrchr(path, '/');
            if (file) {
                /* the name first: a long directory may be cut */
                *file++ = 0;
                snprintf(note, sizeof note, "Saved %.60s in %.180s", file, path);
            } else
                snprintf(note, sizeof note, "Not saved: %.200s", path);
        }
        break;
    case KEY_UP: if (scroll) scroll--; break;
    case KEY_DOWN: scroll++; break;
    case KEY_PGUP: scroll = scroll > 10 ? scroll - 10 : 0; break;
    case KEY_PGDN: scroll += 10; break;
    case 's': sort = (sort + 1) % 4; scroll = 0; break;
    case ' ':
        if (follow) {
            follow = 0;
            break;
        }
        if (health && !input && f == last) {
            follow = 1;
            break;
        }
        if (due)
            due = 0;
        else {
            if (input && f == last)
                select_frame(first);
            play(mono());
        }
        break;
    }
    return TIMELINE_NONE;
}

/* Process names in recordings are untrusted. cv_text handles controls in
 * the UI, but batch output also needs to be safe on a terminal. */
static void print_line(const char *s)
{
    for (const unsigned char *p = (const unsigned char *)s; *p; p++)
        putchar(*p >= 32 && *p < 127 ? *p : '?');
    putchar('\n');
}

static void json_value(const char *name, uint64_t v, unsigned scale)
{
    printf("\"%s\":", name);
    if (v == UINT64_MAX)
        printf("null");
    else if (scale == 1)
        printf("%llu", (unsigned long long)v);
    else
        printf("%.1f", v / (double)scale);
}

/* One object per line; README describes the fields. */
static void report_json(const frame_t *f, const diagnosis_t *d)
{
    static const char *const names[METRICS] = {
        "cpu", "ram", "gpu", "disk", "net_rx", "net_tx", "psi_cpu", "psi_mem", "psi_io"
    };
    printf("{\"time\":%llu.%03u,\"tasks\":%llu,\"metrics\":{",
           (unsigned long long)(f->h.epoch_ms / 1000), (unsigned)(f->h.epoch_ms % 1000),
           (unsigned long long)f->h.count);
    for (int i = 0; i < METRICS; i++) {
        if (i)
            putchar(',');
        json_value(names[i], f->h.value[i], i == RX || i == TX ? 1 : 10);
    }
    printf("},\"status\":\"%s\",\"trend_seconds\":%u,\"alerts\":[",
           d->incomplete ? "incomplete" : d->rss_ready ? "ok" : "collecting", d->seconds);
    for (int i = 0; i < d->count; i++) {
        const finding_t *item = d->items + i;
        printf("%s{\"rule\":\"%s\",\"value\":%.1f,\"limit\":%.1f,\"unit\":\"%s\","
               "\"seconds\":%u,\"pid\":", i ? "," : "", item->rule, item->value,
               item->limit, item->unit, item->seconds);
        if (item->pid)
            printf("%llu", (unsigned long long)item->pid);
        else
            printf("null");
        printf(",\"comm\":");
        output_json_string(stdout, item->pid ? item->name : NULL);
        printf(",\"message\":");
        output_json_string(stdout, item->text);
        putchar('}');
    }
    printf("]}\n");
}

unsigned long timeline_diagnose(int json)
{
    unsigned long alerts = 0;

    for (frame_t *f = input ? first : last; f; f = f->next) {
        char date[48], line[160];
        diagnosis_t d;
        report_for(f, &d);
        alerts += (unsigned long)d.count;
        if (json) {
            report_json(f, &d);
            timeline_release_rows(f);
            continue;
        }
        timestamp(f, date, sizeof date);
        summary(f, line, sizeof line);
        printf("%s.%03u  %d alerts  %s", date, (unsigned)(f->h.epoch_ms % 1000), d.count, line);
        if (f->h.value[PSI_CPU] == UINT64_MAX && f->h.value[PSI_MEM] == UINT64_MAX &&
            f->h.value[PSI_IO] == UINT64_MAX)
            printf("  PSI unavailable");
        if (d.incomplete)
            printf("  incomplete data");
        else if (!d.rss_ready)
            printf("  collecting trends (%u/40 s)", d.seconds);
        putchar('\n');
        for (int i = 0; i < d.count; i++) {
            printf("  ! ");
            print_line(d.items[i].text);
            if (*d.items[i].detail) {
                printf("    ");
                print_line(d.items[i].detail);
            }
        }
        timeline_release_rows(f);
    }
    fflush(stdout);
    return alerts;
}

/* Right-align the selected sample. Never include a future sample in a
 * diagnosis, even when navigating a recording backwards. */
static void health_graph(frame_t *f, int y, int w)
{
    char line[128];
    cv_text(0, y++, w, "RESOURCE             NOW    LIMIT   RECENT SAMPLES  (latest at right)",
            theme_style(ROLE_COL_HEADER));
    for (int i = 0; i < METRICS; i++) {
        uint64_t limit = diagnosis_limit[i] ? diagnosis_limit[i] : UINT64_MAX / 4;
        if (!diagnosis_name[i])
            continue;
        char value[16] = "-", max[16] = "off";
        uint64_t v = f->h.value[i];
        if (v != UINT64_MAX)
            snprintf(value, sizeof value, "%.1f%%", v / 10.);
        if (diagnosis_limit[i])
            snprintf(max, sizeof max, "%g%%", limit / 10.);
        snprintf(line, sizeof line, "%-17s %6s %8s", diagnosis_name[i], value, max);
        cv_text(0, y, w, line, theme_style(v != UINT64_MAX && v >= limit ?
                                          ROLE_CPU_HIGH : ROLE_VALUE));
        int x = w - 1;
        for (frame_t *p = f; p && x >= 36; p = p->prev, x--) {
            v = p->h.value[i];
            int role = v == UINT64_MAX ? ROLE_DIM : v >= limit ? ROLE_CPU_HIGH :
                       v * 4 >= limit * 3 ? ROLE_CPU_MID : ROLE_CPU_LOW;
            cv_put(x, y, v == UINT64_MAX ? '?' : glyph_spark(1 + (int)(v * 7 / 1000)),
                   theme_style(role));
        }
        y++;
    }
}

static void draw_health(frame_t *f, int w, int h, const char *date)
{
    diagnosis_t d;
    char line[256], psi[3][16];
    report_for(f, &d);
    snprintf(line, sizeof line, "SYSTEM HEALTH  %s  %s.%03u  %d alerts%s",
             follow ? "LIVE" : due ? "PLAY" : "PAUSED", date,
             (unsigned)(f->h.epoch_ms % 1000), d.count, output ? "  REC" : "");
    cv_text(0, 0, w, line, theme_style(ROLE_TITLE_FOCUS));
    summary(f, line, sizeof line);
    cv_text(0, 1, w, line, theme_style(ROLE_VALUE));
    for (int i = 0; i < 3; i++) {
        uint64_t v = f->h.value[PSI_CPU + i];
        if (v == UINT64_MAX)
            strcpy(psi[i], "-");
        else
            snprintf(psi[i], sizeof psi[i], "%.1f%%", v / 10.);
    }
    snprintf(line, sizeof line, "PSI some avg10   CPU %s   Memory %s   I/O %s",
             psi[0], psi[1], psi[2]);
    cv_text(0, 2, w, line, theme_style(ROLE_LABEL));
    if (d.incomplete)
        strcpy(line, "Analysis incomplete: could not read sample data");
    else if (!d.rss_ready)
        snprintf(line, sizeof line, "Collecting RSS and network trends: %u/40 s  (max gap 10 s)", d.seconds);
    else
        snprintf(line, sizeof line, "RSS and network trends: 5 checkpoints in %u s", d.seconds);
    cv_text(0, 3, w, line, theme_style(d.incomplete ? ROLE_ALERT : ROLE_DIM));
    size_t rows = h > 5 ? (size_t)(h - 5) : 0;
    size_t count = d.count;
    for (int i = 0; i < d.count; i++)
        count += !!*d.items[i].detail;
    int pick = chosen_index(&d);
    size_t top = 0;             /* first line of the selected alert */
    for (int i = 0; i < pick; i++)
        top += 1 + !!*d.items[i].detail;
    if (top < scroll || !rows)
        scroll = top;
    else if (d.count && top + 1 + !!*d.items[pick].detail > scroll + rows)
        scroll = rows > 1 ? top + 1 + !!*d.items[pick].detail - rows : top;
    if (scroll + rows > count)
        scroll = count > rows ? count - rows : 0;
    if (w >= 48 && rows >= count + 10)
        health_graph(f, 5 + (int)count, w);
    if (!count && !d.incomplete && rows)
        cv_text(0, 4, w, d.seconds < 10 ? "Collecting sustained load data (10 s minimum)"
                                         : "No sustained anomalies detected in available data",
                theme_style(ROLE_VALUE));
    size_t row = 0;
    for (int i = 0; i < d.count; i++) {
        finding_t *item = &d.items[i];
        if (row >= scroll && row - scroll < rows) {
            snprintf(line, sizeof line, "! %s", item->text);
            cv_text(0, 4 + (int)(row - scroll), w, line,
                    theme_style(i == pick ? ROLE_SELECTION : ROLE_CPU_HIGH));
        }
        row++;
        if (*item->detail) {
            if (row >= scroll && row - scroll < rows)
                cv_text(2, 4 + (int)(row - scroll), w - 2, item->detail, theme_style(ROLE_DEFAULT));
            row++;
        }
    }
    snprintf(line, sizeof line, "Esc %s  Up/Dn select  Enter process  R rule  w save  F7 list  Left/Right  Space  End %s",
             input ? "quit" : "live", input ? "last" : "live");
    cv_text(0, h - 1, w, *note ? note : line, theme_style(ROLE_STATUS));
}

void timeline_draw(void)
{
    static const char *order[] = {"CPU", "RSS", "READ", "WRITE"};
    char date[48], line[256];
    frame_t *f = cursor;
    int w = cv_width(), h = cv_height(), y = 2;
    timestamp(f, date, sizeof date);
    if (health) {
        draw_health(f, w, h, date);
        return;
    }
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
    if (timeline_load_rows(f)) {
        cv_text(0, y, w, "Recording read error", theme_style(ROLE_ALERT));
        failed = 1;
    } else {
        size_t visible = h > y + 1 ? (size_t)(h - y - 1) : 0;
        if (scroll + visible > f->h.count)
            scroll = f->h.count > visible ? f->h.count - visible : 0;
        sort_rows(f);
        for (size_t i = scroll; i < f->h.count && y < h - 1; i++) {
            const row_t *r = f->rows + i;
            char rss[32], rd[16], wr[16];
            fmt_size(rss, sizeof rss, le64toh(r->rss));
            rate(rd, le64toh(r->read));
            rate(wr, le64toh(r->write));
            snprintf(line, sizeof line, "%7llu %7.1f %7s %7s %7s  %s",
                     (unsigned long long)le64toh(r->pid), le64toh(r->cpu) / 10.,
                     rss, rd, wr, r->name);
            cv_text(0, y++, w, line, theme_style(is_marked(r) ? ROLE_SELECTION : ROLE_DEFAULT));
        }
    }
    snprintf(line, sizeof line, "Esc %s  F8 health  Left/Right  Space play  [ ] peaks  s sort  w save  Up/Dn  Home/End",
             input ? "quit" : "live");
    cv_text(0, h - 1, w, *note ? note : line, theme_style(ROLE_STATUS));
}
