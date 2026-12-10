/*
 * test_layout.c - layout_to_string() round trips and tree edits.
 *
 * For every preset and example, parse(to_string(parse(x))) must give the
 * same tree: the same text, and the same outline (kinds, sizes, depths).
 *
 * Phase 8: whole frames drawn from the basic fixture at many terminal
 * sizes (down to 1x1), in UTF-8 and in ASCII with 16 colours: no crash,
 * every cursor move inside the screen, no byte above 0x7f in ASCII mode,
 * and the process table keeps PID, %CPU, %MEM and a non-empty COMMAND
 * below 80 columns.
 */
#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "columns.h"
#include "config.h"
#include "layout.h"
#include "panel.h"
#include "snapshot.h"
#include "ui.h"
#include "util.h"

static int failures;

#define CHECK(cond, ...) do { if (!(cond)) { failures++; \
    fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
    fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

static int outline(char *buf, size_t n)
{
    layout_item_t it[64];
    int k = layout_items(it, 64), i;
    size_t len = 0;

    buf[0] = '\0';
    for (i = 0; i < k && len < n; i++)
        len += (size_t)snprintf(buf + len, n - len, "%d:%d:%c:%s|", it[i].node,
                                it[i].depth, it[i].split ? it[i].split : '-',
                                it[i].text);
    return k;
}

static void round_trip(const char *expr)
{
    char err[512], t1[1024], t2[1024], o1[4096], o2[4096];

    if (layout_parse(expr, err, sizeof err) < 0) {
        CHECK(0, "parse '%s': %s", expr, err);
        return;
    }
    CHECK(layout_to_string(t1, sizeof t1) == 0, "to_string '%s'", expr);
    outline(o1, sizeof o1);
    CHECK(layout_parse(t1, err, sizeof err) == 0, "reparse '%s': %s", t1, err);
    CHECK(layout_to_string(t2, sizeof t2) == 0, "to_string 2 '%s'", expr);
    outline(o2, sizeof o2);
    CHECK(strcmp(t1, t2) == 0, "text differs:\n  %s\n  %s", t1, t2);
    CHECK(strcmp(o1, o2) == 0, "tree differs:\n  %s\n  %s", o1, o2);
}


/*
 * Every CSI row;colH of the frame must be inside cols x rows. Returns the
 * number of moves checked, or -1 (and reports) on the first bad one.
 */
static int check_moves(const char *f, size_t n, int cols, int rows,
                       const char *what)
{
    size_t i;
    int moves = 0;

    for (i = 0; i + 1 < n; i++) {
        int r = 0, c = 0, k;

        if (f[i] != '\x1b' || f[i + 1] != '[')
            continue;
        k = (int)i + 2;
        while ((size_t)k < n && f[k] >= '0' && f[k] <= '9')
            r = r * 10 + (f[k++] - '0');
        if ((size_t)k >= n || f[k] != ';')
            continue;
        k++;
        while ((size_t)k < n && f[k] >= '0' && f[k] <= '9')
            c = c * 10 + (f[k++] - '0');
        if ((size_t)k >= n || f[k] != 'H')
            continue;
        moves++;
        if (r < 1 || r > rows || c < 1 || c > cols) {
            CHECK(0, "%s: cursor move to %d;%d outside %dx%d", what, r, c,
                  cols, rows);
            return -1;
        }
    }
    return moves;
}

static void render_sizes(int ascii)
{
    static const int sizes[][2] = {
        { 200, 60 }, { 120, 40 }, { 80, 24 }, { 60, 20 }, { 40, 12 },
        { 40, 10 }, { 39, 10 }, { 20, 6 }, { 2, 2 }, { 1, 1 },
        { 300, 3 }, { 3, 300 }, { 80, 24 },
    };
    config_t cfg;
    static snapshot_t snap;
    char err[256], what[64];
    size_t i, k;

    config_defaults(&cfg);
    cfg.ascii = ascii ? CONFIG_ON : CONFIG_OFF;
    cfg.colors = ascii ? CONFIG_COLOR_16 : CONFIG_COLOR_TRUE;
    cfg.mouse = CONFIG_OFF;
    proc_root_set("tests/fixtures/basic");
    snapshot_init(&snap);
    ui_init(0, 120, 40);
    CHECK(ui_configure(&cfg, 0, err, sizeof err) == 0, "configure: %s", err);
    snapshot_refresh_ex(&snap, 'N', ui_needs());
    ui_snapshot_ready(&snap);
    for (i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        int cols = sizes[i][0], rows = sizes[i][1], pass;

        ui_set_size(cols, rows);
        /* a full frame, then one by differences after a resort */
        for (pass = 0; pass < 2; pass++) {
            const char *f;
            size_t n;

            ui_needs();
            if (pass == 1)
                ui_resort(&snap);
            ui_draw(&snap);
            f = ui_frame_data(&n);
            snprintf(what, sizeof what, "%s %dx%d pass %d",
                     ascii ? "ascii" : "utf-8", cols, rows, pass);
            CHECK(pass == 1 || n > 0, "%s: empty frame", what);
            check_moves(f, n, cols, rows, what);
            if (ascii)
                for (k = 0; k < n; k++)
                    if ((unsigned char)f[k] >= 0x80) {
                        CHECK(0, "%s: byte 0x%02x at %zu", what,
                              (unsigned char)f[k], k);
                        break;
                    }
        }
    }
    ui_free();
    snapshot_free(&snap);
}

/* Below 80 columns the table keeps PID, %CPU, %MEM and the command, and
 * the command keeps at least COL_FLEX_MIN cells while anything else is
 * shown next to it. */
static void narrow_columns(void)
{
    static const int widths[] = { 79, 70, 60, 50, 40, 30, 20, 12, 5, 1 };
    char err[256];
    size_t i;

    CHECK(columns_configure("", err, sizeof err) == 0, "columns: %s", err);
    for (i = 0; i < sizeof widths / sizeof widths[0]; i++) {
        int vis[COL_MAX], n, k, used = -1, has[4] = { 0, 0, 0, 0 };
        unsigned need;
        int w = widths[i];

        n = columns_fit(w, vis, COL_MAX, &need);
        for (k = 0; k < n; k++) {
            const column_t *c = columns_get(vis[k]);

            used += 1 + c->width;
            has[0] |= strcmp(c->id, "pid") == 0;
            has[1] |= strcmp(c->id, "cpu") == 0;
            has[2] |= strcmp(c->id, "mem") == 0;
            has[3] |= strcmp(c->id, "command") == 0;
        }
        CHECK(has[3], "width %d: no command column", w);
        if (w >= 40)
            CHECK(has[0] && has[1] && has[2],
                  "width %d: pid %d cpu %d mem %d", w, has[0], has[1], has[2]);
        if (n > 1)
            CHECK(w - used >= COL_FLEX_MIN,
                  "width %d: command gets %d cells", w, w - used);
    }
}

/* The header notes for a restricted /proc (the data side sets the bits). */
static void restricted_notes(void)
{
    config_t cfg;
    static snapshot_t snap;
    char err[256];
    const char *f;
    size_t n;

    config_defaults(&cfg);
    cfg.ascii = CONFIG_ON;
    cfg.colors = CONFIG_COLOR_NONE;
    cfg.mouse = CONFIG_OFF;
    proc_root_set("tests/fixtures/basic");
    snapshot_init(&snap);
    ui_init(0, 160, 40);
    CHECK(ui_configure(&cfg, 0, err, sizeof err) == 0, "configure: %s", err);
    snapshot_refresh_ex(&snap, 'N', ui_needs());
    snap.restricted = SNAP_RESTRICT_HIDEPID;
    snap.ndenied = 3;
    ui_snapshot_ready(&snap);
    ui_needs();
    ui_draw(&snap);
    f = ui_frame_data(&n);
    CHECK(memmem(f, n, "only your processes are visible", 31) != NULL,
          "hidepid note at 160 columns");
    CHECK(memmem(f, n, "3 unreadable", 12) != NULL, "unreadable count");
    ui_set_size(60, 20);
    ui_needs();
    ui_draw(&snap);
    f = ui_frame_data(&n);
    CHECK(memmem(f, n, "(hidepid", 8) != NULL, "short hidepid note at 60");
    snap.restricted = SNAP_RESTRICT_NOSTAT;
    ui_set_size(120, 40);
    ui_needs();
    ui_draw(&snap);
    f = ui_frame_data(&n);
    CHECK(memmem(f, n, "system stats unavailable", 24) != NULL,
          "no-stat note");
    ui_free();
    snapshot_free(&snap);
}

int main(void)
{
    static const char *const exprs[] = {
        "", "default", "server", "laptop",
        "procs",
        "graph",
        "hsplit(30%, graph:mem, procs)",
        "vsplit(12, header, procs)",
        "vsplit( auto ,header,vsplit(40%,hsplit(50%,cpu,mem),procs))",
        ("vsplit(auto, header, vsplit(40%, hsplit(50%, graph:net.rx, psi), "
         "vsplit(50%, hsplit(50%, temp, net), hsplit(50%, disk, cgroups))))"),
        "vsplit(auto, header, vsplit(70%, procs, guard:auto))",
        "hsplit(60%, procs, detail)",
        "hsplit(auto, topmem:watch, guard)",
    };
    char err[512], t[1024];
    size_t i;
    int n;

    for (i = 0; i < sizeof exprs / sizeof exprs[0]; i++)
        round_trip(exprs[i]);

    /* the built-in layout comes out as its own text and preset name */
    layout_parse("", err, sizeof err);
    layout_to_string(t, sizeof t);
    CHECK(strcmp(t, layout_default()) == 0, "default text: %s", t);
    CHECK(layout_preset_name() && strcmp(layout_preset_name(), "default") == 0,
          "preset name");

    /* every preset is recognised by name once parsed */
    {
        static const char *const presets[] = { "default", "server", "laptop" };

        for (i = 0; i < 3; i++) {
            layout_parse(presets[i], err, sizeof err);
            CHECK(layout_preset_name() &&
                  strcmp(layout_preset_name(), presets[i]) == 0,
                  "preset %s not recognised", presets[i]);
        }
    }

    /* edits */
    layout_parse("vsplit(auto, header, procs)", err, sizeof err);
    n = layout_edit_split(2, 0, "graph:mem", err, sizeof err);
    layout_to_string(t, sizeof t);
    CHECK(strcmp(t, "vsplit(auto, header, hsplit(50%, procs, graph:mem))") == 0,
          "split: %s", t);
    CHECK(n == 4 && layout_node_panel(n) >= 0 &&
          layout_panel(layout_node_panel(n))->ops == &PANEL_GRAPH,
          "split selects the new panel (%d)", n);
    CHECK(layout_remap(1) == 1, "procs keeps its index (%d)", layout_remap(1));
    n = layout_edit_swap(2, err, sizeof err);
    layout_to_string(t, sizeof t);
    CHECK(strcmp(t, "vsplit(auto, header, hsplit(50%, graph:mem, procs))") == 0,
          "swap: %s", t);
    CHECK(layout_remap(1) == 2, "procs moves to 2 (%d)", layout_remap(1));
    n = layout_edit_remove(3, err, sizeof err);
    layout_to_string(t, sizeof t);
    CHECK(strcmp(t, "vsplit(auto, header, procs)") == 0, "remove: %s", t);
    CHECK(n == 2, "remove selects the sibling (%d)", n);
    n = layout_edit_replace(1, "cpu", err, sizeof err);
    layout_to_string(t, sizeof t);
    CHECK(strcmp(t, "vsplit(auto, cpu, procs)") == 0, "replace: %s", t);
    CHECK(layout_edit_remove(0, err, sizeof err) < 0, "root removal refused");
    CHECK(layout_edit_replace(1, "nope", err, sizeof err) < 0 &&
          strstr(err, "unknown panel"), "bad panel refused: %s", err);
    layout_to_string(t, sizeof t);
    CHECK(strcmp(t, "vsplit(auto, cpu, procs)") == 0, "kept after error: %s", t);
    CHECK(layout_split_set(0, "40%", err, sizeof err) == 0, "set size");
    CHECK(layout_split_set(0, "140%", err, sizeof err) < 0, "bad size");
    layout_to_string(t, sizeof t);
    CHECK(strcmp(t, "vsplit(40%, cpu, procs)") == 0, "size: %s", t);
    CHECK(layout_load("laptop", err, sizeof err) == 0 &&
          strcmp(layout_preset_name(), "laptop") == 0, "load preset");

    narrow_columns();
    render_sizes(0);
    render_sizes(1);
    restricted_notes();

    if (failures) {
        fprintf(stderr, "test_layout: %d failures\n", failures);
        return 1;
    }
    printf("test_layout: ok\n");
    return 0;
}
