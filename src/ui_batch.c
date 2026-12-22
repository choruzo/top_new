/*
 * ui_batch.c - the batch text output (-b): the process list as plain
 * lines, without the frame buffer.
 *
 * Part of the user interface split out of ui.c; what the ui_*.c files
 * share is declared in ui_internal.h.
 */
#define _GNU_SOURCE

#include "ui_internal.h"

/* ------------------------------------------------------------------ */
/* batch output                                                        */
/* ------------------------------------------------------------------ */

/*
 * Copy text into dst replacing every control character with '?': C0 bytes,
 * DEL and the UTF-8 encoded C1 range (U+0080..U+009F, i.e. 0xC2 0x80..0x9F).
 * A process name is attacker-controlled (prctl/exec), so this is what keeps
 * it from injecting terminal sequences into batch output. (The canvas does
 * the same for the interactive screen.)
 */
static void sanitize_text(char *dst, size_t cap, const char *text)
{
    size_t i = 0, o = 0;

    while (text[i] && o < cap - 1) {
        unsigned char c = (unsigned char)text[i];

        int n;

        if (c < 0x80) {
            dst[o++] = (c < 0x20 || c == 0x7F) ? '?' : (char)c;
            i++;
            continue;
        }
        /* a lone 0x80..0xFF byte is not passed on: 0x9B is CSI on a
         * terminal in 8-bit mode */
        n = cv_utf8_len(text + i);
        if (n == 0 || (c == 0xC2 && (unsigned char)text[i + 1] <= 0x9F) ||
            o + (size_t)n > cap - 1) {
            dst[o++] = '?';
            i += n ? (size_t)n : 1;
            continue;
        }
        memcpy(dst + o, text + i, (size_t)n);
        o += (size_t)n;
        i += (size_t)n;
    }
    dst[o] = '\0';
}

#define BATCH_LINE 4096         /* command lines can be long */

static void batch_line(const char *text)
{
    char clean[BATCH_LINE];

    sanitize_text(clean, sizeof clean, text);
    term_buf_puts(&g_out, clean);
    term_buf_append(&g_out, "\n", 1);
}

/* One table cell: right-aligned cells may overflow, left-aligned ones are
 * cut to their width, the flexible one is printed whole. */
static void batch_cell(char *line, size_t cap, size_t *len,
                       const column_t *c, const char *text, int first)
{
    int n;

    if (*len >= cap)
        return;
    if (c->width == 0)
        n = snprintf(line + *len, cap - *len, "%s%s", first ? "" : " ", text);
    else if (c->align == ALIGN_RIGHT)
        n = snprintf(line + *len, cap - *len, "%s%*s", first ? "" : " ",
                     c->width, text);
    else
        n = snprintf(line + *len, cap - *len, "%s%-*.*s", first ? "" : " ",
                     c->width, c->width, text);
    if (n > 0)
        *len += (size_t)n;
    if (*len >= cap)
        *len = cap - 1;
}

void draw_batch(const snapshot_t *s)
{
    char line[BATCH_LINE], tbuf[32], upbuf[64];
    struct tm tmv;
    time_t now = time(NULL);
    double buffcache;
    size_t i, len, nv;
    int k, nc = columns_count();

    localtime_r(&now, &tmv);
    strftime(tbuf, sizeof tbuf, "%H:%M:%S", &tmv);
    fmt_uptime(upbuf, sizeof upbuf, s->uptime);

    snprintf(line, sizeof line,
             "mtop - %s up %s,  load average: %.2f, %.2f, %.2f",
             tbuf, upbuf, s->load[0], s->load[1], s->load[2]);
    batch_line(line);
    /* like top -H: in thread mode the counts are threads */
    snprintf(line, sizeof line,
             "%s: %zu total, %d running, %d sleeping, %d stopped, %d zombie",
             g_threads ? "Threads" : "Tasks",
             s->nprocs, s->nrun, s->nsleep, s->nstop, s->nzomb);
    batch_line(line);
    snprintf(line, sizeof line,
             "%%Cpu(s): %5.1f us, %5.1f sy, %5.1f ni, %5.1f id, "
             "%5.1f wa, %5.1f hi, %5.1f si, %5.1f st",
             s->cpu_pct[0], s->cpu_pct[2], s->cpu_pct[1], s->cpu_pct[3],
             s->cpu_pct[4], s->cpu_pct[5], s->cpu_pct[6], s->cpu_pct[7]);
    batch_line(line);
    buffcache = (double)(s->mem.buffers + s->mem.cached + s->mem.sreclaim) / 1024.0;
    snprintf(line, sizeof line,
             "MiB Mem : %10.1f total, %10.1f free, %10.1f used, %10.1f buff/cache",
             (double)s->mem.total / 1024.0,
             (double)s->mem.free_ / 1024.0,
             ((double)s->mem.total - (double)s->mem.avail) / 1024.0,
             buffcache);
    batch_line(line);
    snprintf(line, sizeof line,
             "MiB Swap: %10.1f total, %10.1f free, %10.1f used. %10.1f avail Mem",
             (double)s->mem.swap_total / 1024.0,
             (double)s->mem.swap_free / 1024.0,
             (double)(s->mem.swap_total - s->mem.swap_free) / 1024.0,
             (double)s->mem.avail / 1024.0);
    batch_line(line);
    /* only when /proc hides something, so the usual output is unchanged */
    if (s->restricted & SNAP_RESTRICT_HIDEPID)
        batch_line("Note: /proc hidepid: only your processes are visible");
    if (s->restricted & SNAP_RESTRICT_NOSTAT)
        batch_line("Note: system stats unavailable (/proc/stat or meminfo)");
    if (s->ndenied > 0) {
        snprintf(line, sizeof line, "Note: %d process%s could not be read",
                 s->ndenied, s->ndenied == 1 ? "" : "es");
        batch_line(line);
    }
    batch_line("");

    len = 0;
    line[0] = '\0';
    for (k = 0; k < nc; k++)
        batch_cell(line, sizeof line, &len, columns_get(k),
                   columns_get(k)->title, k == 0);
    batch_line(line);

    /* the view applies config_t.user, cmdline and hide_kthreads; in tree
     * mode the rows follow the tree and the command gets its prefix */
    nv = procs_rows();
    for (i = 0; i < nv; i++) {
        const proc_t *p = procs_row(s, i);

        if (!p)
            break;
        len = 0;
        line[0] = '\0';
        for (k = 0; k < nc; k++) {
            const column_t *c = columns_get(k);
            char cell[BATCH_LINE];

            if (ui_tree_mode() && strcmp(c->id, "command") == 0) {
                char pre[TREE_DEPTH_MAX * 9 + 8];
                size_t pl;

                procs_tree_prefix(i, 0, pre, sizeof pre);
                pl = strlen(pre);
                memcpy(cell, pre, pl + 1);
                column_cell(c, p, cell + pl, sizeof cell - pl);
            } else {
                column_cell(c, p, cell, sizeof cell);
            }
            batch_cell(line, sizeof line, &len, c, cell, k == 0);
        }
        batch_line(line);
    }
    term_buf_append(&g_out, "\n", 1);
}
