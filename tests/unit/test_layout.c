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

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "canvas.h"
#include "capture.h"
#include "columns.h"
#include "glyphs.h"
#include "term.h"
#include "timeline.h"
#include "timeline_internal.h"
#include "view.h"
#include "config.h"
#include "layout.h"
#include "panel.h"
#include "guard.h"
#include "profile.h"
#include "setup.h"
#include "snapshot.h"
#include "sysstats.h"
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

/*
 * Code points whose width a terminal may see differently: emoji, bidi and
 * format controls, combining marks. The canvas must count them so that a
 * row never reaches past its width (a process name spoofing the next row).
 */
static void canvas_widths(void)
{
    static const struct { const char *s; int w; } cases[] = {
        { "\xF0\x9F\x9A\x80\xF0\x9F\x9A\x80\xF0\x9F\x9A\x80rkt", 9 }, /* 3 rockets */
        { "\xE2\x80\xAE" "abc", 4 },            /* U+202E RLO: '?' */
        { "\xE2\x81\xA6" "x", 2 },              /* U+2066 LRI */
        { "\xEF\xBB\xBF", 1 },                  /* U+FEFF */
        { "\xE2\x80\x8D", 1 },                  /* ZWJ */
        { "e\xCC\x81", 1 },                     /* e + U+0301 */
        { "a\xE0\xA4\x81", 1 },                 /* U+0901 (Mn, not 0300..036F) */
        { "\xE2\x98\x94", 2 },                  /* U+2614 umbrella, wide */
        { "\xF0\x9F\xA6\x80", 2 },              /* U+1F980 crab */
        { "\xF0\x9F\xAA\x90", 2 },              /* U+1FA90 ringed planet */
        { "\xE2\x98\xBA\xEF\xB8\x8F", 2 },      /* U+263A + VS16: 1 + '?' */
        { "\xF0\x9F\x87\xAA\xF0\x9F\x87\xB8", 2 }, /* flag: two '?' */
        { "\xE4\xB8\xAD", 2 },                  /* CJK */
        { "\xC3\xA9", 1 },
    };
    char big[512], frame_txt[64];
    term_buf_t out = { 0 };
    size_t i, len = 0;
    int used;

    glyphs_init(CONFIG_OFF);
    CHECK(cv_resize(10, 3) == 0, "cv_resize");
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        int w = cv_text_width(cases[i].s);

        CHECK(w == cases[i].w, "width of case %zu: %d, want %d", i, w,
              cases[i].w);
    }
    /* 60 rockets and a forged tail: clipped at the row's 10 columns */
    for (i = 0; i < 60; i++) {
        memcpy(big + len, "\xF0\x9F\x9A\x80", 4);
        len += 4;
    }
    memcpy(big + len, "FORGED\xE2\x80\xAE", 10);
    big[len + 9] = '\0';
    cv_clear();
    used = cv_text(0, 1, 10, big, (style_t){ 0, 0, 0 });
    CHECK(used == 10, "rockets: %d columns", used);
    cv_text(0, 2, 10, "\xE2\x80\xAE" "ab\xE2\x81\xA9", (style_t){ 0, 0, 0 });
    cv_render(&out);
    CHECK(check_moves(out.data, out.len, 10, 3, "widths") >= 0, "moves");
    CHECK(memmem(out.data, out.len, "FORGED", 6) == NULL, "tail drawn");
    CHECK(memmem(out.data, out.len, "\xE2\x80\xAE", 3) == NULL &&
          memmem(out.data, out.len, "\xE2\x81\xA9", 3) == NULL,
          "bidi control passed to the terminal");
    snprintf(frame_txt, sizeof frame_txt, "?ab?");
    CHECK(memmem(out.data, out.len, frame_txt, 4) != NULL, "bidi as '?'");
    term_buf_free(&out);
    cv_free();
}

/* Write the frame to /dev/null: ui_render() is what ends a key hold. */
static void render_quietly(const snapshot_t *s)
{
    int fd = dup(STDOUT_FILENO), nul = open("/dev/null", O_WRONLY);

    ui_draw(s);
    fflush(stdout);
    dup2(nul, STDOUT_FILENO);
    ui_render();
    dup2(fd, STDOUT_FILENO);
    close(fd);
    close(nul);
}

/*
 * The filter line: stray UTF-8 bytes become '?', so the text stays valid
 * and drawing it with the cursor on a character cannot overflow (12
 * continuation bytes after 'a' used to). Then keys typed ahead of the kill
 * confirmation: the 'n' that came with the 'x' must not answer it.
 */
static void input_keys(void)
{
    config_t cfg;
    static snapshot_t snap;
    char err[256];
    double delay = 2.0;
    const char *f;
    size_t n;
    int i;

    config_defaults(&cfg);
    cfg.ascii = CONFIG_OFF;
    cfg.mouse = CONFIG_OFF;
    proc_root_set("tests/fixtures/basic");
    snapshot_init(&snap);
    ui_init(0, 120, 40);
    CHECK(ui_configure(&cfg, 0, err, sizeof err) == 0, "configure: %s", err);
    snapshot_refresh_ex(&snap, 'N', ui_needs());
    ui_snapshot_ready(&snap);
    ui_needs();
    render_quietly(&snap);

    ui_handle_key(&snap, '/', &delay);
    ui_handle_key(&snap, 'a', &delay);
    for (i = 0; i < 12; i++)
        ui_handle_key(&snap, 0x80, &delay);
    ui_handle_key(&snap, KEY_HOME, &delay);
    ui_draw(&snap);
    CHECK(strcmp(view_text(), "a????????????") == 0, "stray bytes: '%s'",
          view_text());
    ui_handle_key(&snap, KEY_END, &delay);
    ui_handle_key(&snap, 0xBF, &delay);                 /* Latin-1 '¿' */
    ui_handle_key(&snap, 0xC3, &delay);                 /* é */
    ui_handle_key(&snap, 0xA9, &delay);
    ui_handle_key(&snap, 0xE2, &delay);                 /* cut short */
    ui_handle_key(&snap, 'b', &delay);
    ui_handle_key(&snap, 0xC0, &delay);                 /* never valid */
    ui_handle_key(&snap, 0xAF, &delay);
    ui_handle_key(&snap, 0xED, &delay);                 /* surrogate */
    ui_handle_key(&snap, 0xA0, &delay);
    ui_handle_key(&snap, 0x80, &delay);
    CHECK(strcmp(view_text(), "a?????????????\xC3\xA9?b???") == 0,
          "utf-8 input: '%s'", view_text());
    ui_handle_key(&snap, KEY_HOME, &delay);
    ui_draw(&snap);
    ui_handle_key(&snap, 0x15, &delay);          /* Ctrl-U */
    ui_handle_key(&snap, 0x1b, &delay);                 /* close the line */
    render_quietly(&snap);

    /* 'x' and 'n' in one read: the dialog stays */
    ui_handle_key(&snap, 'x', &delay);
    ui_handle_key(&snap, 'n', &delay);
    render_quietly(&snap);
    f = ui_frame_data(&n);
    CHECK(memmem(f, n, "[y/N]", 5) != NULL, "type-ahead answered the dialog");
    ui_handle_key(&snap, 'n', &delay);                  /* seen: answers */
    ui_draw(&snap);
    f = ui_frame_data(&n);
    CHECK(memmem(f, n, "[y/N]", 5) == NULL, "dialog not closed by 'n'");
    ui_free();
    snapshot_free(&snap);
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

/* Does the frame hold text t (the canvas writes runs of plain text)? */
static int frame_has(const char *t)
{
    size_t n;
    const char *f = ui_frame_data(&n);

    return memmem(f, n, t, strlen(t)) != NULL;
}

/*
 * 1.1: the gpu panel on the sysfs fixture (an amdgpu card with a busy
 * figure and an i915 card without one), at every size down to 1x1, and
 * with no GPU at all.
 */
static void gpu_panel(void)
{
    static const int sizes[][2] = {
        { 120, 40 }, { 80, 24 }, { 40, 10 }, { 30, 6 }, { 20, 4 },
        { 2, 2 }, { 1, 1 }, { 120, 40 },
    };
    config_t cfg;
    static snapshot_t snap;
    static sysstats_t ss;
    char err[256], what[64];
    size_t i;

    config_defaults(&cfg);
    cfg.ascii = CONFIG_ON;
    cfg.colors = CONFIG_COLOR_16;
    cfg.mouse = CONFIG_OFF;
    snprintf(cfg.layout, sizeof cfg.layout, "vsplit(70%%, gpu, procs)");
    proc_root_set("tests/fixtures/basic");
    sys_root_set("tests/fixtures/sysdata/sys");
    snapshot_init(&snap);
    sysstats_init(&ss);
    ui_init(0, 120, 40);
    CHECK(ui_configure(&cfg, 0, err, sizeof err) == 0, "configure: %s", err);
    CHECK((ui_needs() & SYS_NEED_GPU) != 0, "gpu panel asks for SYS_NEED_GPU");
    snapshot_refresh_ex(&snap, 'N', ui_needs());
    sysstats_refresh(&ss, &snap, ui_needs() & SYS_NEED_MASK, mono());
    snap.sys = &ss;
    ui_snapshot_ready(&snap);
    for (i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        const char *f;
        size_t n;

        ui_set_size(sizes[i][0], sizes[i][1]);
        ui_needs();
        ui_draw(&snap);
        f = ui_frame_data(&n);
        snprintf(what, sizeof what, "gpu %dx%d", sizes[i][0], sizes[i][1]);
        check_moves(f, n, sizes[i][0], sizes[i][1], what);
        if (i == 0) {
            CHECK(frame_has("busy n/a (i915 has no sysfs figure)"),
                  "i915 busy n/a");
            CHECK(frame_has("Intel Iris Xe Graphics"), "i915 name");
            CHECK(frame_has("1.0G/4.0G"), "amdgpu vram");
            CHECK(frame_has("700/2000 MHz"), "amdgpu clock");
            CHECK(frame_has("GPU processes"), "process list shown");
            CHECK((ui_needs() & PROC_NEED_GPU) != 0,
                  "room for the list: PROC_NEED_GPU");
        }
    }
    /* a short panel: no process list, no fdinfo walk */
    CHECK(layout_load("vsplit(3, gpu, procs)", err, sizeof err) == 0,
          "short layout: %s", err);
    ui_layout_edited();
    ui_set_size(120, 24);
    ui_needs();
    ui_draw(&snap);
    CHECK((ui_needs() & PROC_NEED_GPU) == 0,
          "short gpu panel: no fdinfo (h %d, cards %d)",
          layout_panel(0)->rect.h, layout_panel(0)->hidden);
    CHECK((ui_needs() & SYS_NEED_GPU) != 0, "short gpu panel: sysfs still");

    /* no card at all */
    sys_root_set("tests/fixtures/basic");
    sysstats_refresh(&ss, &snap, SYS_NEED_GPU, mono());
    ui_set_size(120, 40);
    ui_draw(&snap);
    CHECK(frame_has("no GPU found in tests/fixtures/basic/class/drm"),
          "no GPU message");
    sys_root_set("/sys");
    ui_free();
    sysstats_free(&ss);
    snapshot_free(&snap);
}

/*
 * 1.1: switching profiles at run time, from the p menu and from the
 * setup screen's Profiles tab: the look changes (columns, delay, theme),
 * the guard rules never do, (none) goes back to mtoprc, and saving and
 * deleting go through profile.c.
 */
static void profile_switch(void)
{
    static snapshot_t snap;
    config_t cfg;
    char dir[] = "/tmp/mtop-test-prof.XXXXXX", path[512], err[256];
    double delay = 2.0;
    FILE *fp;
    int rules;

    if (!mkdtemp(dir)) {
        CHECK(0, "mkdtemp");
        return;
    }
    setenv("XDG_CONFIG_HOME", dir, 1);
    snprintf(path, sizeof path, "%s/mtop", dir);
    mkdir(path, 0700);
    snprintf(path, sizeof path, "%s/mtop/profiles", dir);
    mkdir(path, 0700);
    snprintf(path, sizeof path, "%s/mtop/profiles/narrow.rc", dir);
    fp = fopen(path, "w");
    if (!fp) {
        CHECK(0, "cannot write %s", path);
        return;
    }
    fprintf(fp, "columns = pid command\ndelay = 7\ntheme = light\n"
                "rule = name:zzz rss > 50G -> term\n");
    fclose(fp);

    config_defaults(&cfg);
    cfg.ascii = CONFIG_OFF;
    cfg.mouse = CONFIG_OFF;
    proc_root_set("tests/fixtures/basic");
    snapshot_init(&snap);
    guard_init();
    CHECK(guard_add("name:keepme rss > 40G -> term", err, sizeof err) >= 0,
          "guard_add: %s", err);
    rules = guard_count();
    ui_init(0, 120, 40);
    ui_keep_cli_setting("ascii", "on");
    CHECK(ui_configure(&cfg, 0, err, sizeof err) == 0, "configure: %s", err);
    snapshot_refresh_ex(&snap, 'N', ui_needs());
    ui_snapshot_ready(&snap);
    render_quietly(&snap);

    /* p, Down, Enter: the first saved profile */
    ui_handle_key(&snap, 'p', &delay);
    render_quietly(&snap);
    CHECK(frame_has("Profile (guard rules stay)"), "profile menu title");
    ui_handle_key(&snap, KEY_DOWN, &delay);
    ui_handle_key(&snap, '\r', &delay);
    CHECK(strcmp(profile_active(), "narrow") == 0, "active: '%s'",
          profile_active());
    CHECK(columns_count() == 2, "profile columns (%d)", columns_count());
    CHECK(delay == 7.0, "profile delay (%g)", delay);
    CHECK(glyphs_ascii(), "--ascii kept across the switch");
    CHECK(guard_count() == rules, "rules unchanged (%d, was %d)",
          guard_count(), rules);
    render_quietly(&snap);
    CHECK(frame_has("narrow 7.0s"), "active profile on the status line");

    /* (none): back to mtoprc (here: the defaults) */
    CHECK(ui_profile_switch(&snap, "", &delay) & UI_REQ_REFRESH, "switch");
    CHECK(profile_active()[0] == '\0', "no profile active");
    CHECK(columns_count() > 2 && delay == 2.0, "defaults back");
    CHECK(guard_count() == rules, "rules unchanged after (none)");

    /* a missing profile changes nothing */
    ui_profile_switch(&snap, "nope", &delay);
    CHECK(profile_active()[0] == '\0' && delay == 2.0, "missing profile");

    /* save as new (no question), then overwrite asks y/N */
    ui_profile_ask_save("saved");
    snprintf(path, sizeof path, "%s/mtop/profiles/saved.rc", dir);
    CHECK(access(path, F_OK) == 0, "saved.rc written");
    CHECK(strcmp(profile_active(), "saved") == 0, "saved becomes active");
    ui_profile_ask_save("saved");
    render_quietly(&snap);
    CHECK(frame_has("Overwrite profile 'saved'"), "overwrite asks");
    ui_handle_key(&snap, 'n', &delay);

    /* delete asks, then removes the file and the active mark */
    ui_profile_ask_delete("saved");
    render_quietly(&snap);
    CHECK(frame_has("Delete profile 'saved'"), "delete asks");
    ui_handle_key(&snap, 'y', &delay);
    CHECK(access(path, F_OK) != 0, "saved.rc deleted");
    CHECK(profile_active()[0] == '\0', "deleted profile not active");

    ui_free();
    snapshot_free(&snap);
    guard_free();
    snprintf(path, sizeof path, "%s/mtop/profiles/narrow.rc", dir);
    unlink(path);
    snprintf(path, sizeof path, "%s/mtop/profiles", dir);
    rmdir(path);
    snprintf(path, sizeof path, "%s/mtop", dir);
    rmdir(path);
    rmdir(dir);
    unsetenv("XDG_CONFIG_HOME");
}

static int press(int key)
{
    static timeline_request_t req;

    return timeline_key(key, &req);
}

static void expect_frame(const char *text)
{
    term_buf_t out = {0};

    cv_clear();
    cv_invalidate();
    timeline_draw();
    cv_render(&out);
    CHECK(memmem(out.data, out.len, text, strlen(text)), "history missing %s", text);
    term_buf_free(&out);
}

static void time_machine(void)
{
    sysstats_t sys = {0};
    proc_t p = {.pid = 123, .starttime = 10, .comm = "departed"};
    snapshot_t s = {.sys = &sys, .procs = &p, .nprocs = 1};
    char dir[] = "/tmp/mtop-history-XXXXXX", path[128];
    struct stat st;

    if (!mkdtemp(dir)) {
        CHECK(0, "cannot create recording directory");
        return;
    }
    snprintf(path, sizeof path, "%s/sample", dir);
    CHECK(cv_resize(100, 18) == 0, "history canvas");
    CHECK(timeline_init(1, path, NULL) == 0, "create recording");
    CHECK(timeline_push(&s, 0) == 0, "first sample");
    strcpy(p.comm, "replacement");
    p.starttime++;
    s.cpu_pct[0] = 96;
    CHECK(timeline_push(&s, 5) == 0, "peak sample");
    s.nprocs = 0;
    s.cpu_pct[0] = 10;
    CHECK(timeline_push(&s, 8) == 0, "empty sample");
    CHECK(timeline_open(), "history opens");
    press(KEY_HOME);
    expect_frame("departed");
    press(']');
    expect_frame("replacement");
    expect_frame("96.0%");
    press(KEY_HOME);
    CHECK(timeline_push(&s, 61) == 0, "expiry");
    expect_frame("replacement");
    press(KEY_ESC);
    CHECK(!timeline_active(), "back to live");
    CHECK(!timeline_free(), "recording closed");
    CHECK(!stat(path, &st) && (st.st_mode & 0777) == 0600, "private file");
    CHECK(!timeline_init(0, NULL, path), "read recording");
    CHECK(!timeline_needs(), "replay requests no live data");
    expect_frame("departed");
    press(' ');
    double due = timeline_due();
    CHECK(due > 0 && !timeline_tick(due - 1) && timeline_tick(due), "playback deadline");
    expect_frame("replacement");
    press(' ');
    CHECK(!timeline_due(), "playback paused");
    press(KEY_END);
    expect_frame("0 tasks");
    press('[');
    expect_frame("replacement");
    press(KEY_HOME);
    expect_frame("departed");
    timeline_free();
    unlink(path);
    rmdir(dir);
    cv_free();
}

static int timeline_count(void)
{
    int n = 0;

    for (frame_t *f = timeline_first(); f; f = f->next)
        n++;
    return n;
}

static int count_captures(const char *dir, const char *prefix)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    int n = 0;

    while (d && (e = readdir(d)))
        n += !strncmp(e->d_name, prefix, strlen(prefix));
    if (d)
        closedir(d);
    return n;
}

static void captures(void)
{
    sysstats_t sys = {0};
    proc_t p = {.pid = 123, .starttime = 10, .comm = "victim"};
    snapshot_t s = {.sys = &sys, .procs = &p, .nprocs = 1};
    char root[] = "/tmp/mtop-capture-XXXXXX", dir[128], path[4096], again[4096], name[4400];
    struct stat st;
    size_t cut;
    int i;

    if (!mkdtemp(root)) {
        CHECK(0, "cannot create capture directory");
        return;
    }
    setenv("XDG_STATE_HOME", root, 1);
    snprintf(dir, sizeof dir, "%s/mtop/incidents", root);
    CHECK(!timeline_init(1, NULL, NULL), "init capture history");
    CHECK(capture_save(1, 0, path, sizeof path) < 0, "nothing to capture yet");
    for (i = 10; i < 13; i++)
        CHECK(!timeline_push(&s, i), "history sample");
    CHECK(!capture_save(0, 12, path, sizeof path) && !capture_active(), "manual capture");
    CHECK(!stat(path, &st) && (st.st_mode & 0777) == 0600 && st.st_size == 8 + 3 * 176,
          "manual capture has the three samples");
    /* old automatic captures are rotated; similar names are not ours */
    for (i = 0; i < CAPTURE_KEEP + 5; i++) {
        struct timespec old[2] = {{1000 + i, 0}, {1000 + i, 0}};
        int fd;

        snprintf(name, sizeof name, "%s/auto-20000101-0000%02d.mtop", dir, i);
        fd = open(name, O_CREAT | O_WRONLY, 0600);
        CHECK(fd >= 0 && !futimens(fd, old), "old capture");
        close(fd);
    }
    snprintf(name, sizeof name, "%s/auto-notes.mtop", dir);
    close(open(name, O_CREAT | O_WRONLY, 0600));
    CHECK(!capture_save(1, 12, path, sizeof path) && capture_active(), "automatic capture");
    CHECK(count_captures(dir, "auto-2") == CAPTURE_KEEP, "rotation keeps the newest");
    CHECK(count_captures(dir, "snap-") == 1 && !stat(name, &st), "other files are kept");
    snprintf(name, sizeof name, "%s/auto-20000101-000005.mtop", dir);
    CHECK(stat(name, &st), "the oldest went first");
    CHECK(!timeline_push(&s, 20), "tail sample");
    CHECK(!capture_save(1, 21, again, sizeof again) && !strcmp(path, again),
          "a second trigger extends the same file");
    CHECK(!timeline_push(&s, 50) && capture_active(), "still in the extended tail");
    CHECK(!timeline_push(&s, 52) && !capture_active(), "tail ends");
    CHECK(!stat(path, &st) && st.st_size == 8 + 5 * 176, "history plus tail");
    /* the byte limit also holds while the tail grows: an old capture that
     * filled the rest of it has to go, the open one stays */
    for (i = 0; i < CAPTURE_KEEP + 5; i++) {
        snprintf(name, sizeof name, "%s/auto-20000101-0000%02d.mtop", dir, i);
        unlink(name);
    }
    snprintf(name, sizeof name, "%s/auto-20010101-000000.mtop", dir);
    {
        int fd = open(name, O_CREAT | O_WRONLY, 0600);
        /* the new file and the previous capture, which is newer */
        long long used = 8 + 176LL * timeline_count() + st.st_size;
        struct timespec old[2] = {{900, 0}, {900, 0}};

        CHECK(fd >= 0 && !ftruncate(fd, CAPTURE_KEEP_BYTES - used) &&
              !futimens(fd, old), "big old capture");
        close(fd);
    }
    CHECK(!capture_save(1, 53, again, sizeof again) && !stat(name, &st), "it just fits");
    CHECK(!timeline_push(&s, 54) && capture_active() && stat(name, &st) &&
          !stat(again, &st), "tail growth frees the oldest");
    timeline_free();
    CHECK(!timeline_init(0, NULL, path), "capture can be replayed");
    CHECK(timeline_first()->h.elapsed_ms == 0, "time starts at the first sample");
    timeline_free();
    /* a parent directory that cannot be created is an error, not a crash */
    CHECK(!timeline_init(1, NULL, NULL) && !timeline_push(&s, 1), "new history");
    setenv("XDG_STATE_HOME", path, 1);
    CHECK(capture_save(0, 1, again, sizeof again) < 0 && *again, "bad directory");
    timeline_free();
    unsetenv("XDG_STATE_HOME");
    cut = strlen(dir);
    {
        DIR *d = opendir(dir);
        struct dirent *e;

        while (d && (e = readdir(d)))
            if (e->d_name[0] != '.')
                unlinkat(dirfd(d), e->d_name, 0);
        if (d)
            closedir(d);
    }
    rmdir(dir);
    dir[cut - strlen("/incidents")] = 0;
    rmdir(dir);
    rmdir(root);
}

static void traffic_ten_seconds(void)
{
    net_stat_t net = {.name = "eth0", .rx_bps = 1024, .tx_bps = 1024};
    sysstats_t sys = {.nets = &net, .nnets = 1};
    snapshot_t s = {.sys = &sys};

    CHECK(!timeline_init(1, NULL, NULL), "init ten-second history");
    for (int i = 0; i < 8; i++) {
        if (i == 6)
            net.rx_bps = 3 * 1024 * 1024;
        CHECK(!timeline_push(&s, 10 * i), "ten-second sample %d", i);
        CHECK(timeline_alerts() == (i == 7), "ten-second RX surge at sample %d", i);
    }
    timeline_free();
}

static void diagnostics(void)
{
    const unsigned long long mib = 1024ULL * 1024;
    net_stat_t net = {.name = "eth0", .rx_bps = 1024, .tx_bps = -1};
    disk_stat_t disk = {.util = 95};
    gpu_stat_t gpu = {.busy = -1};
    sysstats_t sys = {.nets = &net, .nnets = 1, .disks = &disk, .ndisks = 1,
                      .gpus = &gpu, .ngpus = 1, .psi_mem = {.have = 1, .some10 = 12}};
    proc_t p[2] = {{.pid = 42, .starttime = 10, .comm = "worker",
                    .pcpu = 92, .io_rrate = 2000, .io_wrate = 3000},
                   {.pid = 7, .starttime = 20, .comm = "reused"}};
    snapshot_t s = {.sys = &sys, .procs = p, .nprocs = 2,
                    .cpu_pct = {92}, .mem = {.total = 100, .avail = 30}};
    char dir[] = "/tmp/mtop-diag-XXXXXX", path[128];

    if (!mkdtemp(dir)) {
        CHECK(0, "cannot create diagnosis directory");
        return;
    }
    snprintf(path, sizeof path, "%s/sample", dir);
    CHECK(cv_resize(100, 25) == 0, "diagnosis canvas");
    CHECK(!timeline_init(1, path, NULL), "init diagnostics");
    CHECK(timeline_needs() & SYS_NEED_PSI, "pressure data requested");
    for (int i = 0; i <= 8; i++) {
        p[0].rss = (100 + i * 10) * mib;
        p[1].rss = (100 + i * 50) * mib;
        if (i == 4)
            p[1].starttime++;
        if (i >= 7)
            net.rx_bps = 3 * mib;
        CHECK(!timeline_push(&s, 5 * i), "diagnostic sample %d", i);
        if (!i)
            CHECK(timeline_health(), "follow live health");
        if (i < 2)
            CHECK(!timeline_alerts(), "no alert on short spikes");
        else if (i < 8)
            CHECK(timeline_alerts() == 3, "CPU, PSI and disk only");
    }
    CHECK(timeline_alerts() == 5, "two extra trend alerts");
    expect_frame("SYSTEM HEALTH");
    expect_frame("CPU busy 92.0%");
    expect_frame("Memory pressure 12.0%");
    expect_frame("Disk busy 95.0%");
    expect_frame("Top observed: worker");
    expect_frame("Network RX surge");
    expect_frame("Steady RSS growth: worker (42)");
    press(KEY_HOME);
    expect_frame("0 alerts");
    press(KEY_END);
    expect_frame("5 alerts");
    {
        /* alerts: CPU, disk, memory pressure, RX, RSS growth */
        static const struct { const char *rule; int pid; } want[] = {
            {"pid:42 cpu > 74% for 10s -> snapshot", 42},
            {"pid:42 io > 1M/s for 10s -> snapshot", 42},
            {"system psi.mem > 10 for 10s -> snapshot", 0},
            {NULL, 0},
            {"pid:42 rss > 225M for 5s -> snapshot", 42},
        };
        timeline_request_t req;
        char err[256];

        for (int i = 0; i < 5; i++) {
            memset(&req, 0, sizeof req);
            int got = timeline_key('R', &req);
            CHECK(got == (want[i].rule ? TIMELINE_RULE : TIMELINE_NONE), "rule for alert %d", i);
            if (want[i].rule)
                CHECK(!strcmp(req.rule, want[i].rule) && !guard_check(req.rule, err, sizeof err),
                      "alert %d rule: %s", i, req.rule);
            else
                expect_frame("No rule can watch this alert");
            if (want[i].pid)
                CHECK(timeline_key('\r', &req) == TIMELINE_PROCESS && req.pid == want[i].pid &&
                      req.start == 10, "alert %d process", i);
            press(KEY_DOWN);
        }
        press(KEY_DOWN);
        expect_frame("5 alerts");
        CHECK(cv_resize(100, 7) == 0, "short canvas");
        expect_frame("Steady RSS growth");      /* the selection stays visible */
        CHECK(cv_resize(100, 25) == 0, "canvas");
        timeline_locate(42, 10);
        expect_frame("COMMAND");
        CHECK(timeline_health(), "health again");
        press(KEY_PGUP);
    }
    s.cpu_pct[0] = 3;
    sys.psi_mem.have = 0;
    disk.util = 3;
    net.rx_bps = -1;
    p[0].rss = 100 * mib;
    CHECK(!timeline_push(&s, 45) && !timeline_alerts(), "recovery and missing data");
    expect_frame("0 alerts");
    s.cpu_pct[0] = 98;
    CHECK(!timeline_push(&s, 60), "new spike after gap");
    CHECK(!timeline_alerts(), "gap resets evidence");
    timeline_free();
    CHECK(!timeline_init(0, NULL, path), "replay diagnostics");
    press(KEY_F(8));
    expect_frame("0 alerts");
    press(KEY_END);
    press(KEY_LEFT);
    press(KEY_LEFT);
    expect_frame("5 alerts");
    expect_frame("Memory pressure 12.0%");
    expect_frame("Steady RSS growth: worker");
    CHECK(press('R') == TIMELINE_NONE, "no rules in a replay");
    expect_frame("need a live session");
    press('w');
    expect_frame("already a recording");
    CHECK(press('\r') == TIMELINE_NONE, "replay goes to the list");
    expect_frame("COMMAND");
    timeline_free();
    unlink(path);
    rmdir(dir);
    cv_free();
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
        "vsplit(60%, hsplit(50%, gpu, graph:gpu), procs)",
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
    canvas_widths();
    input_keys();
    render_sizes(0);
    render_sizes(1);
    restricted_notes();
    gpu_panel();
    profile_switch();
    time_machine();
    captures();
    diagnostics();
    traffic_ten_seconds();

    if (failures) {
        fprintf(stderr, "test_layout: %d failures\n", failures);
        return 1;
    }
    printf("test_layout: ok\n");
    return 0;
}
