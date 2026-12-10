/*
 * test_layout.c - layout_to_string() round trips and tree edits.
 *
 * For every preset and example, parse(to_string(parse(x))) must give the
 * same tree: the same text, and the same outline (kinds, sizes, depths).
 */
#include <stdio.h>
#include <string.h>

#include "layout.h"
#include "panel.h"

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

    if (failures) {
        fprintf(stderr, "test_layout: %d failures\n", failures);
        return 1;
    }
    printf("test_layout: ok\n");
    return 0;
}
