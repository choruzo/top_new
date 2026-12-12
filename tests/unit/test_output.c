/*
 * test_output.c - --json and --csv: validity, escaping, view filtering and
 * raw column values. A small JSON parser checks every document; it follows
 * RFC 8259 and also rejects invalid UTF-8, so the fixture escapes are really
 * exercised.
 */
#define _GNU_SOURCE

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cmdline.h"
#include "columns.h"
#include "output.h"
#include "proc.h"
#include "procinfo.h"
#include "snapshot.h"
#include "util.h"
#include "view.h"

static int checks, failures;

static void check(int yes, const char *name)
{
    checks++;
    if (!yes) {
        fprintf(stderr, "FAIL %s\n", name);
        failures++;
    }
}

/* ---- a small RFC 8259 validator -------------------------------------- */

typedef struct {
    const char *p;
} jp_t;

static void jws(jp_t *j)
{
    while (*j->p == ' ' || *j->p == '\t' || *j->p == '\r' || *j->p == '\n')
        j->p++;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int utf8_len(const unsigned char *p)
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

static int jstring(jp_t *j)
{
    const unsigned char *p;

    if (*j->p != '"')
        return -1;
    p = (const unsigned char *)j->p + 1;
    while (*p) {
        int len;

        if (*p == '"') {
            j->p = (const char *)p + 1;
            return 0;
        }
        if (*p == '\\') {
            p++;
            switch (*p) {
            case '"': case '\\': case '/': case 'b': case 'f':
            case 'n': case 'r': case 't':
                p++;
                break;
            case 'u':
                if (hexval((char)p[1]) < 0 || hexval((char)p[2]) < 0 ||
                    hexval((char)p[3]) < 0 || hexval((char)p[4]) < 0)
                    return -1;
                p += 5;
                break;
            default:
                return -1;
            }
            continue;
        }
        if (*p < 0x20)
            return -1;
        len = utf8_len(p);
        if (!len)
            return -1;
        p += len;
    }
    return -1;
}

static int jnumber(jp_t *j)
{
    const char *p = j->p;

    if (*p == '-')
        p++;
    if (*p == '0') {
        p++;
    } else if (*p >= '1' && *p <= '9') {
        while (*p >= '0' && *p <= '9')
            p++;
    } else {
        return -1;
    }
    if (*p == '.') {
        p++;
        if (!(*p >= '0' && *p <= '9'))
            return -1;
        while (*p >= '0' && *p <= '9')
            p++;
    }
    if (*p == 'e' || *p == 'E') {
        p++;
        if (*p == '+' || *p == '-')
            p++;
        if (!(*p >= '0' && *p <= '9'))
            return -1;
        while (*p >= '0' && *p <= '9')
            p++;
    }
    j->p = p;
    return 0;
}

static int jvalue(jp_t *j);

static int jarray(jp_t *j)
{
    j->p++;
    jws(j);
    if (*j->p == ']') {
        j->p++;
        return 0;
    }
    for (;;) {
        if (jvalue(j) != 0)
            return -1;
        jws(j);
        if (*j->p == ',') {
            j->p++;
            continue;
        }
        if (*j->p == ']') {
            j->p++;
            return 0;
        }
        return -1;
    }
}

static int jobject(jp_t *j)
{
    j->p++;
    jws(j);
    if (*j->p == '}') {
        j->p++;
        return 0;
    }
    for (;;) {
        if (jstring(j) != 0)
            return -1;
        jws(j);
        if (*j->p != ':')
            return -1;
        j->p++;
        if (jvalue(j) != 0)
            return -1;
        jws(j);
        if (*j->p == ',') {
            j->p++;
            jws(j);
            continue;
        }
        if (*j->p == '}') {
            j->p++;
            return 0;
        }
        return -1;
    }
}

static int jvalue(jp_t *j)
{
    jws(j);
    if (*j->p == '{')
        return jobject(j);
    if (*j->p == '[')
        return jarray(j);
    if (*j->p == '"')
        return jstring(j);
    if (*j->p == '-' || (*j->p >= '0' && *j->p <= '9'))
        return jnumber(j);
    if (strncmp(j->p, "true", 4) == 0) { j->p += 4; return 0; }
    if (strncmp(j->p, "false", 5) == 0) { j->p += 5; return 0; }
    if (strncmp(j->p, "null", 4) == 0) { j->p += 4; return 0; }
    return -1;
}

static int json_valid(const char *text)
{
    jp_t j = { text };

    if (jvalue(&j) != 0) {
        fprintf(stderr, "invalid JSON near: %.80s\n", j.p);
        return 0;
    }
    jws(&j);
    if (*j.p) {
        fprintf(stderr, "trailing JSON near: %.80s\n", j.p);
        return 0;
    }
    return 1;
}

/* ---- helpers --------------------------------------------------------- */

static char *mem_json(const snapshot_t *s, size_t *len)
{
    char *buf = NULL;
    FILE *f = open_memstream(&buf, len);

    if (!f)
        return NULL;
    output_json(f, s);
    fclose(f);
    return buf;
}

static void base_snapshot(snapshot_t *s, proc_t *p, int pid, const char *comm)
{
    memset(s, 0, sizeof *s);
    memset(p, 0, sizeof *p);
    p->pid = pid;
    p->ppid = 1;
    p->tgid = pid;
    p->uid = 0;
    p->state = 'S';
    p->priority = 20;
    p->nice = 0;
    p->nthreads = 1;
    p->utime = 100;
    p->stime = 50;
    p->starttime = 1000;
    p->vsize = 1000000;
    p->rss = 2000000;
    p->shr = 500000;
    p->pcpu = 12.3;
    p->pmem = 1.2;
    p->nfds = 7;
    p->pss = 123456;
    p->swap = 0;
    p->io_read = 1;
    p->io_write = 1;
    p->io_rrate = 0;
    p->io_wrate = 0;
    snprintf(p->comm, sizeof p->comm, "%s", comm);
    s->procs = p;
    s->nprocs = 1;
    s->uptime = 1000.0;
    s->load[0] = 0.5; s->load[1] = 0.4; s->load[2] = 0.3;
    s->cpu_pct[0] = 10; s->cpu_pct[3] = 90;
    s->mem.total = 1000; s->mem.free_ = 500;
    s->mem.avail = 600; s->mem.buffers = 10; s->mem.cached = 20;
    s->mem.swap_total = 100; s->mem.swap_free = 50;
    s->nrun = 1;
    /* what the collector actually asked for (shr/io/fds/pss/cgroup) */
    s->need = columns_need_all();
}

static void synthetic_tests(void)
{
    snapshot_t s;
    proc_t p;
    char *buf;
    size_t len = 0;
    char err[256];

    check(columns_configure("pid,user,pri,ni,virt,res,shr,state,cpu,mem,time,"
                            "command,threads,tgid,io_r,io_w,fds,pss,swap",
                            err, sizeof err) == 0,
          "configure columns");
    view_set_text("");
    view_set_user(0, 0);
    view_set_hide_kthreads(0);
    view_set_only_watched(0);
    view_set_cmdline(0);

    /* Quotes, backslashes, controls and one invalid UTF-8 byte. */
    {
        static const char weird[] = {
            'a', '"', 'b', '\\', 'c', 0x01, 0x1f, (char)0x9b, 'd',
            (char)0xc3, (char)0xa9, '\0'
        };

        base_snapshot(&s, &p, 42, weird);
        view_build(&s);
        buf = mem_json(&s, &len);
        check(buf != NULL && json_valid(buf), "synthetic JSON is valid");
        if (buf) {
            check(strstr(buf, "\\\"b") != NULL, "JSON escapes a quote");
            check(strstr(buf, "\\\\c") != NULL, "JSON escapes a backslash");
            check(strstr(buf, "\\u0001") != NULL, "JSON escapes control chars");
            check(strstr(buf, "\\ufffd") != NULL,
                  "JSON replaces invalid UTF-8");
            check(strstr(buf, "\xc3\xa9") != NULL,
                  "JSON keeps valid UTF-8");
            free(buf);
        }
    }

    /* NaN and unknown data become null, never a number. */
    {
        base_snapshot(&s, &p, 43, "nan");
        p.io_rrate = NAN;
        p.io_wrate = -1.0;
        p.nfds = -1;
        p.pss = ULLONG_MAX;
        p.pmem = NAN;
        view_build(&s);
        buf = mem_json(&s, &len);
        check(buf != NULL && json_valid(buf), "JSON with unknown values is valid");
        if (buf) {
            check(strstr(buf, "\"io_r\":null") != NULL, "NaN rate is null");
            check(strstr(buf, "\"io_w\":null") != NULL,
                  "unknown rate is null");
            check(strstr(buf, "\"fds\":null") != NULL, "unknown fds is null");
            check(strstr(buf, "\"pss\":null") != NULL, "unknown pss is null");
            check(strstr(buf, "\"mem\":null") != NULL, "NaN percentage is null");
            free(buf);
        }
    }

    /* Optional fields are omitted (not null) when the frame did not collect
     * them: a default view never opens statm, so there is no "shr" key. */
    {
        check(columns_configure("pid,user,res,command", err, sizeof err) == 0,
              "configure columns without SHR");
        base_snapshot(&s, &p, 44, "noshr");
        check((s.need & PROC_NEED_SHR) == 0, "need does not ask for SHR");
        view_build(&s);
        buf = mem_json(&s, &len);
        check(buf != NULL && json_valid(buf), "JSON without SHR is valid");
        if (buf) {
            check(strstr(buf, "\"shr\"") == NULL,
                  "SHR field is omitted when it was not collected");
            check(strstr(buf, "\"io_r\"") == NULL &&
                  strstr(buf, "\"pss\"") == NULL &&
                  strstr(buf, "\"cgroup\"") == NULL,
                  "other uncollected optional fields are omitted too");
            free(buf);
        }
    }

    /* GPU columns: JSON keys and CSV raw values, unknown values are null /
     * empty instead of a made-up zero. */
    {
        char *csv = NULL;
        FILE *f;

        check(strstr(columns_known(), "gpu gpu_mem") != NULL,
              "columns_known lists gpu and gpu_mem");
        check(columns_configure("pid,gpu,gpu_mem,command", err,
                                sizeof err) == 0,
              "configure GPU columns");
        base_snapshot(&s, &p, 45, "gpuproc");
        p.gpu = 12.3;
        p.gpu_mem = 1048576;
        view_build(&s);
        buf = mem_json(&s, &len);
        check(buf != NULL && json_valid(buf), "JSON with GPU is valid");
        if (buf) {
            check(strstr(buf, "\"gpu\":12.3") != NULL,
                  "JSON gpu percentage");
            check(strstr(buf, "\"gpu_mem\":1048576") != NULL,
                  "JSON gpu_mem bytes");
        }
        free(buf);

        f = open_memstream(&csv, &len);
        if (f) {
            output_csv(f, &s, 1);
            fclose(f);
        }
        check(csv && strcmp(csv, "pid,gpu,gpu_mem,command\r\n"
                                "45,12.3,1048576,gpuproc\r\n") == 0,
              "CSV GPU raw values");
        free(csv);

        p.gpu = -1.0;
        p.gpu_mem = ULLONG_MAX;
        view_build(&s);
        buf = mem_json(&s, &len);
        if (buf) {
            check(strstr(buf, "\"gpu\":null") != NULL &&
                  strstr(buf, "\"gpu_mem\":null") != NULL,
                  "JSON unknown GPU values are null");
        }
        free(buf);
    }

    /* CSV: RFC 4180 quoting around the command column. */
    {
        char *csv = NULL;
        FILE *f;

        check(columns_configure("pid,command", err, sizeof err) == 0,
              "configure CSV columns");
        base_snapshot(&s, &p, 42, "a,b\"c");
        view_build(&s);
        f = open_memstream(&csv, &len);
        check(f != NULL, "open CSV stream");
        if (f) {
            output_csv(f, &s, 1);
            fclose(f);
        }
        check(csv && strcmp(csv, "pid,command\r\n42,\"a,b\"\"c\"\r\n") == 0,
              "CSV quotes and doubles quotes");
        check(csv && strchr(csv, '\n') && csv[strlen(csv) - 1] == '\n',
              "CSV rows are CRLF");
        free(csv);
    }

    /* CSV has no escape for control bytes: C0, DEL, invalid UTF-8 and
     * UTF-8 that encodes a C1 codepoint (U+0080..U+009F) become '?'. */
    {
        static const char weird[] = "\x1b[41mEVIL\x07\xc2\x9b\x80\x7fZ";
        static const char want[] =
            "pid,command\r\n43,?[41mEVIL????Z\r\n";
        char *csv = NULL;
        FILE *f;

        check(columns_configure("pid,command", err, sizeof err) == 0,
              "configure CSV columns for controls");
        base_snapshot(&s, &p, 43, weird);
        view_build(&s);
        f = open_memstream(&csv, &len);
        check(f != NULL, "open CSV stream for controls");
        if (f) {
            output_csv(f, &s, 1);
            fclose(f);
        }
        check(csv && strcmp(csv, want) == 0,
              "CSV replaces control bytes and keeps valid UTF-8");
        check(csv && strchr(csv, '\x1b') == NULL &&
              strchr(csv, '\x07') == NULL && strchr(csv, 0x7f) == NULL &&
              strchr(csv, (char)0x80) == NULL,
              "CSV contains no raw C0, DEL or invalid byte");
        free(csv);
    }
}

static void fixture_tests(void)
{
    snapshot_t s;
    char *buf;
    size_t len = 0;

    sysconst_init();
    view_set_text("");
    view_set_user(0, 0);
    view_set_hide_kthreads(0);
    view_set_only_watched(0);
    view_set_cmdline(1);
    {
        char err[256];

        check(columns_configure("pid,user,pri,ni,virt,res,shr,state,cpu,mem,"
                                "time,command,threads,io_r,fds,pss,cgroup",
                                err, sizeof err) == 0,
              "configure fixture columns");
    }

    proc_root_set("tests/fixtures/escapes");
    snapshot_init(&s);
    snapshot_refresh_ex(&s, 'N', columns_need_all());
    view_build(&s);
    buf = mem_json(&s, &len);
    check(buf != NULL && json_valid(buf), "escapes fixture JSON is valid");
    if (buf) {
        check(strstr(buf, "\\u001b") != NULL, "escapes fixture ESC is escaped");
        check(json_valid(buf), "escapes fixture is still valid JSON");
        free(buf);
    }
    snapshot_free(&s);

    proc_root_set("tests/fixtures/basic");
    snapshot_init(&s);
    snapshot_refresh_ex(&s, 'N', columns_need_all());
    view_build(&s);
    buf = mem_json(&s, &len);
    check(buf != NULL && json_valid(buf), "basic fixture JSON is valid");
    if (buf) {
        check(strstr(buf, "\"cmdline\":\"/sbin/init\"") != NULL,
              "cmdline mode fills cmdline");
        check(strstr(buf, "\"procs\":[") != NULL, "JSON has a procs array");
        free(buf);
    }

    /* CSV on the same view: one header and one row per visible process. */
    {
        char *csv = NULL;
        FILE *f = open_memstream(&csv, &len);
        size_t lines = 0;
        const char *p2;

        check(f != NULL, "open fixture CSV stream");
        if (f) {
            output_csv(f, &s, 1);
            fclose(f);
        }
        for (p2 = csv; p2 && *p2; p2++)
            if (*p2 == '\n')
                lines++;
        check(csv && lines == view_count() + 1, "CSV has a header and one row each");
        check(csv && strncmp(csv, "pid,user,pri,", 13) == 0,
              "CSV header uses column ids");
        free(csv);
    }
    snapshot_free(&s);
}

int main(void)
{
    sysconst_init();
    synthetic_tests();
    fixture_tests();
    view_free();
    cmdline_free();
    cgroup_free();
    user_cache_free();
    printf("output: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
