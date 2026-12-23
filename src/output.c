/*
 * output.c - machine-readable output of one snapshot: --json and --csv.
 * Both read the same view the batch text output uses, so user, text,
 * kernel-thread and -p filters apply.
 */
#define _GNU_SOURCE

#include "output.h"

#include <math.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "procinfo.h"
#include "cmdline.h"
#include "columns.h"
#include "proc.h"
#include "util.h"
#include "view.h"

/*
 * Wall-clock seconds for the "time" field. Tests set MTOP_FAKE_TIME so the
 * expected files do not change on every run; it is documented in README.
 */
static double output_now(void)
{
    const char *fake = getenv("MTOP_FAKE_TIME");
    struct timespec ts;

    if (fake && *fake) {
        char *end;
        double v = strtod(fake, &end);

        if (end != fake && *end == '\0' && isfinite(v))
            return v;
    }
    if (clock_gettime(CLOCK_REALTIME, &ts) == 0)
        return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
    return (double)time(NULL);
}

/* Length of a valid UTF-8 sequence at p (1 for ASCII), or 0 when invalid. */
static int utf8_seq_len(const unsigned char *p)
{
    unsigned char c = p[0];

    if (c < 0x80)
        return 1;
    if (c >= 0xc2 && c <= 0xdf)
        return (p[1] >= 0x80 && p[1] <= 0xbf) ? 2 : 0;
    if (c == 0xe0)
        return (p[1] >= 0xa0 && p[1] <= 0xbf &&
                p[2] >= 0x80 && p[2] <= 0xbf) ? 3 : 0;
    if ((c >= 0xe1 && c <= 0xec) || (c >= 0xee && c <= 0xef))
        return (p[1] >= 0x80 && p[1] <= 0xbf &&
                p[2] >= 0x80 && p[2] <= 0xbf) ? 3 : 0;
    if (c == 0xed)
        return (p[1] >= 0x80 && p[1] <= 0x9f &&
                p[2] >= 0x80 && p[2] <= 0xbf) ? 3 : 0;
    if (c == 0xf0)
        return (p[1] >= 0x90 && p[1] <= 0xbf &&
                p[2] >= 0x80 && p[2] <= 0xbf &&
                p[3] >= 0x80 && p[3] <= 0xbf) ? 4 : 0;
    if (c >= 0xf1 && c <= 0xf3)
        return (p[1] >= 0x80 && p[1] <= 0xbf &&
                p[2] >= 0x80 && p[2] <= 0xbf &&
                p[3] >= 0x80 && p[3] <= 0xbf) ? 4 : 0;
    if (c == 0xf4)
        return (p[1] >= 0x80 && p[1] <= 0x8f &&
                p[2] >= 0x80 && p[2] <= 0xbf &&
                p[3] >= 0x80 && p[3] <= 0xbf) ? 4 : 0;
    return 0;
}

/* Write a JSON string: control chars as \u00XX, invalid UTF-8 as U+FFFD. */
void output_json_string(FILE *f, const char *s)
{
    const unsigned char *p = (const unsigned char *)s;

    if (!s) {
        fputs("null", f);
        return;
    }
    fputc('"', f);
    while (*p) {
        unsigned char c = *p;
        int len;

        if (c == '"' || c == '\\') {
            fputc('\\', f);
            fputc((int)c, f);
            p++;
            continue;
        }
        if (c < 0x20) {
            fprintf(f, "\\u%04x", c);
            p++;
            continue;
        }
        len = utf8_seq_len(p);
        if (c == 0x7f || (len == 2 && c == 0xc2 && p[1] <= 0x9f)) {
            /* DEL and the C1 controls (U+009B is CSI for some terminals)
             * are escaped, so `cat`-ing the output stays harmless. */
            fprintf(f, "\\u%04x", c == 0x7f ? 0x7f : p[1]);
            p += c == 0x7f ? 1 : 2;
        } else if (len) {
            fwrite(p, 1, (size_t)len, f);
            p += len;
        } else {
            fputs("\\ufffd", f);
            p++;
        }
    }
    fputc('"', f);
}

static void json_number(FILE *f, double v)
{
    if (!isfinite(v))
        fputs("null", f);
    else
        fprintf(f, "%.1f", v);
}

static void json_number2(FILE *f, double v)
{
    if (!isfinite(v))
        fputs("null", f);
    else
        fprintf(f, "%.2f", v);
}

static void json_bytes(FILE *f, unsigned long long v)
{
    if (v == ULLONG_MAX)
        fputs("null", f);
    else
        fprintf(f, "%llu", v);
}

/* CPU ticks to seconds; 0 before sysconst_init() instead of an infinity. */
static double ticks_seconds(unsigned long long ticks)
{
    long hz = sysconst()->hz;

    return hz > 0 ? (double)ticks / (double)hz : 0.0;
}

/* Rates are unknown (not zero) before a second sample. */
static void json_rate(FILE *f, double v)
{
    if (!(v >= 0.0) || !isfinite(v))
        fputs("null", f);
    else
        fprintf(f, "%.1f", v);
}

void output_json(FILE *f, const snapshot_t *s)
{
    /*
     * Optional fields are emitted only for data this frame really asked for.
     * The columns may have changed after collection (a resize, the setup
     * screen), so columns_need_all() is not the truth here; s->need is.
     */
    unsigned need = s->need;
    size_t i, n = view_count();
    int c;

    fprintf(f, "{\"time\":%.3f,\"uptime\":", output_now());
    json_number2(f, s->uptime);
    fputs(",\"load\":[", f);
    json_number2(f, s->load[0]);
    fputc(',', f);
    json_number2(f, s->load[1]);
    fputc(',', f);
    json_number2(f, s->load[2]);
    fputc(']', f);

    fputs(",\"cpu\":", f);
    {
        static const char *const names[8] = {
            "us", "ni", "sy", "id", "wa", "hi", "si", "st"
        };

        fputc('{', f);
        for (c = 0; c < 8; c++) {
            if (c)
                fputc(',', f);
            fprintf(f, "\"%s\":", names[c]);
            json_number(f, s->cpu_pct[c]);
        }
        fputc('}', f);
    }

    fprintf(f,
            ",\"mem\":{\"total\":%llu,\"free\":%llu,\"avail\":%llu,"
            "\"buffers\":%llu,\"cached\":%llu,\"swap_total\":%llu,"
            "\"swap_free\":%llu}",
            s->mem.total * 1024ULL, s->mem.free_ * 1024ULL,
            s->mem.avail * 1024ULL, s->mem.buffers * 1024ULL,
            s->mem.cached * 1024ULL, s->mem.swap_total * 1024ULL,
            s->mem.swap_free * 1024ULL);

    fprintf(f,
            ",\"tasks\":{\"total\":%d,\"running\":%d,\"sleeping\":%d,"
            "\"stopped\":%d,\"zombie\":%d},\"procs\":[",
            (int)s->nprocs, s->nrun, s->nsleep, s->nstop, s->nzomb);

    for (i = 0; i < n; i++) {
        const proc_t *p = view_get(s, i);
        const char *cl;

        if (!p)
            continue;
        if (i)
            fputc(',', f);
        fprintf(f,
                "{\"pid\":%d,\"ppid\":%d,\"user\":", p->pid, p->ppid);
        output_json_string(f, user_of(p->uid));
        fprintf(f,
                ",\"uid\":%lu,\"state\":", (unsigned long)p->uid);
        {
            char st[2] = { p->state ? p->state : '?', '\0' };

            output_json_string(f, st);
        }
        fprintf(f,
                ",\"pri\":%ld,\"nice\":%ld,\"threads\":%d,"
                "\"virt\":%llu,\"res\":%llu",
                p->priority, p->nice, p->nthreads,
                p->vsize, p->rss);
        if (need & PROC_NEED_SHR) {
            fputs(",\"shr\":", f);
            json_bytes(f, p->shr);
        }
        fputs(",\"cpu\":", f);
        json_number(f, p->pcpu);
        fputs(",\"mem\":", f);
        json_number(f, p->pmem);
        fprintf(f, ",\"time\":%.2f,\"start\":%.2f,\"comm\":",
                ticks_seconds(p->utime + p->stime),
                ticks_seconds(p->starttime));
        output_json_string(f, p->comm);
        fputs(",\"cmdline\":", f);
        cl = view_cmdline() ? cmdline_get(p->pid, p->starttime) : NULL;
        output_json_string(f, cl);

        if (need & PROC_NEED_IO) {
            fputs(",\"io_r\":", f);
            json_rate(f, p->io_rrate);
            fputs(",\"io_w\":", f);
            json_rate(f, p->io_wrate);
        }
        if (need & PROC_NEED_NET) {
            fputs(",\"net_rx\":", f);
            json_rate(f, p->net_rx);
            fputs(",\"net_tx\":", f);
            json_rate(f, p->net_tx);
        }
        if (need & PROC_NEED_FDS) {
            fputs(",\"fds\":", f);
            if (p->nfds < 0)
                fputs("null", f);
            else
                fprintf(f, "%d", p->nfds);
        }
        if (need & PROC_NEED_SMAPS) {
            fputs(",\"pss\":", f);
            json_bytes(f, p->pss);
            fputs(",\"swap\":", f);
            json_bytes(f, p->swap);
        }
        if (need & PROC_NEED_GPU) {
            fputs(",\"gpu\":", f);
            if (p->gpu >= 0.0 && isfinite(p->gpu))
                fprintf(f, "%.1f", p->gpu);
            else
                fputs("null", f);
            fputs(",\"gpu_mem\":", f);
            json_bytes(f, p->gpu_mem);
        }
        if (need & PROC_NEED_CGROUP) {
            const char *cg = cgroup_get(p->pid, p->starttime);

            fputs(",\"cgroup\":", f);
            output_json_string(f, (cg && *cg) ? cg : NULL);
        }
        fputc('}', f);
    }

    fputs("]}\n", f);
}

/* RFC 4180: quote when the field contains a comma, a quote or a newline. */
static int csv_needs_quote(const char *s)
{
    const char *p;

    for (p = s; *p; p++)
        if (*p == ',' || *p == '"' || *p == '\r' || *p == '\n')
            return 1;
    return 0;
}

/*
 * A process name is attacker-controlled. Unlike JSON, CSV has no escape for
 * control bytes, so C0 (except the RFC 4180 CR/LF handled by quoting), DEL,
 * and invalid UTF-8 (including lone C1 bytes) become '?'. Valid UTF-8,
 * including a sequence that encodes a C1 codepoint, is kept as is.
 */
static void csv_put(FILE *f, const char *s)
{
    const unsigned char *p = (const unsigned char *)s;

    while (*p) {
        unsigned char c = *p;
        int len;

        if (c == '\r' || c == '\n') {
            fputc((int)c, f);
            p++;
            continue;
        }
        if (c == '"') {
            fputc('"', f);
            fputc('"', f);
            p++;
            continue;
        }
        if (c < 0x20 || c == 0x7f) {
            fputc('?', f);
            p++;
            continue;
        }
        len = utf8_seq_len(p);
        /* U+0080..U+009F (C2 80..C2 9F) are C1 controls: U+009B is CSI
         * for some terminals even in UTF-8, so they never go out raw. */
        if (len == 2 && c == 0xc2 && p[1] <= 0x9f) {
            fputc('?', f);
            p += 2;
        } else if (len) {
            fwrite(p, 1, (size_t)len, f);
            p += len;
        } else {
            fputc('?', f);
            p++;
        }
    }
}

static void csv_field(FILE *f, const char *s)
{
    int quote = csv_needs_quote(s);

    if (quote)
        fputc('"', f);
    csv_put(f, s);
    if (quote)
        fputc('"', f);
}

void output_csv(FILE *f, const snapshot_t *s, int first_frame)
{
    int ncol = columns_count(), c;
    size_t i, n = view_count();

    if (first_frame) {
        for (c = 0; c < ncol; c++) {
            if (c)
                fputc(',', f);
            csv_field(f, columns_get(c)->id);
        }
        fputs("\r\n", f);
    }
    for (i = 0; i < n; i++) {
        const proc_t *p = view_get(s, i);
        char buf[4096];

        if (!p)
            continue;
        for (c = 0; c < ncol; c++) {
            if (c)
                fputc(',', f);
            if (column_raw_value(columns_get(c), p, buf, sizeof buf))
                csv_field(f, buf);
        }
        fputs("\r\n", f);
    }
}
