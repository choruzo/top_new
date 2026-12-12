/*
 * test_theme.c - role overrides as the colour editor uses them: reading
 * a role back as spec text, setting and dropping overrides, and what a
 * colour becomes at each colour level.
 */
#include <stdio.h>
#include <string.h>

#include "theme.h"

static int failures;

#define CHECK(cond, ...) do { if (!(cond)) { failures++; \
    fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
    fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

static void spec_is(style_t st, const char *want)
{
    char buf[64];

    theme_spec_format(st, buf, sizeof buf);
    CHECK(strcmp(buf, want) == 0, "spec '%s', want '%s'", buf, want);
}

static void test_format(void)
{
    style_t st = { COLOR_DEFAULT, COLOR_DEFAULT, 0 };
    char small[8];

    spec_is(st, "default");
    st.attr = ATTR_BOLD;
    spec_is(st, "default bold");
    st = (style_t){ COLOR_RGB(0xe0, 0x6c, 0x75), COLOR_DEFAULT, 0 };
    spec_is(st, "#e06c75");
    st = (style_t){ COLOR_RGB(0, 0, 0), COLOR_RGB(0xff, 0xff, 0xff),
                    ATTR_BOLD | ATTR_DIM | ATTR_REVERSE };
    spec_is(st, "#000000 on #ffffff bold dim reverse");
    st = (style_t){ COLOR_DEFAULT, COLOR_RGB(0x20, 0x20, 0x20), 0 };
    spec_is(st, "default on #202020");
    /* truncated, but terminated */
    theme_spec_format(st, small, sizeof small);
    CHECK(strlen(small) == sizeof small - 1, "truncated to '%s'", small);
}

/* every role's spec reads back through theme_override() unchanged */
static void test_round_trip(void)
{
    char spec[64], again[64], err[256];
    int t, r;

    for (t = 0; t < theme_count(); t++) {
        theme_set(theme_name_at(t));
        for (r = 0; r < ROLE_COUNT; r++) {
            theme_role_spec(r, spec, sizeof spec);
            CHECK(theme_override(theme_role_name(r), spec, err, sizeof err) == 0,
                  "%s %s: '%s' rejected: %s", theme_name(), theme_role_name(r),
                  spec, err);
            theme_role_spec(r, again, sizeof again);
            CHECK(strcmp(spec, again) == 0, "%s: '%s' became '%s'",
                  theme_role_name(r), spec, again);
        }
        theme_clear_overrides();
    }
    theme_set("dark");
}

static void test_set_reset(void)
{
    style_t base = theme_role_base(ROLE_CPU_HIGH), st, got;
    char spec[64], err[256];

    theme_clear_overrides();
    CHECK(!theme_role_custom(ROLE_CPU_HIGH), "custom without override");
    st = (style_t){ COLOR_RGB(1, 2, 3), COLOR_RGB(4, 5, 6), ATTR_DIM | 0x80 };
    CHECK(theme_role_set(ROLE_CPU_HIGH, st) == 0, "set");
    CHECK(theme_role_custom(ROLE_CPU_HIGH), "not custom after set");
    CHECK(theme_overrides() == 1, "%d overrides", theme_overrides());
    got = theme_role_get(ROLE_CPU_HIGH);
    CHECK(got.fg == st.fg && got.bg == st.bg && got.attr == ATTR_DIM,
          "get after set");
    CHECK(theme_role_spec(ROLE_CPU_HIGH, spec, sizeof spec) == 1 &&
          strcmp(spec, "#010203 on #040506 dim") == 0, "spec '%s'", spec);
    /* the theme's own value is unchanged */
    got = theme_role_base(ROLE_CPU_HIGH);
    CHECK(got.fg == base.fg && got.bg == base.bg && got.attr == base.attr,
          "base changed");

    /* setting the theme's value back drops the override */
    CHECK(theme_role_set(ROLE_CPU_HIGH, base) == 0, "set base");
    CHECK(!theme_role_custom(ROLE_CPU_HIGH) && theme_overrides() == 0,
          "override kept for the theme's value");

    /* reset keeps the others in order */
    theme_override("border", "#111111", err, sizeof err);
    theme_override("label", "#222222", err, sizeof err);
    theme_override("swap", "#333333", err, sizeof err);
    theme_role_reset(ROLE_LABEL);
    CHECK(theme_overrides() == 2 && theme_role_custom(ROLE_BORDER) &&
          theme_role_custom(ROLE_SWAP) && !theme_role_custom(ROLE_LABEL),
          "reset of one");
    got = theme_role_get(ROLE_LABEL);
    base = theme_role_base(ROLE_LABEL);
    CHECK(got.fg == base.fg, "label not back to the theme");
    theme_role_reset(ROLE_LABEL);           /* not overridden: nothing */
    CHECK(theme_overrides() == 2, "second reset");
    CHECK(theme_role_set(ROLE_COUNT, st) < 0, "bad role accepted");

    /* attributes in an override also replace those without colours */
    theme_init(LEVEL_NONE);
    theme_role_set(ROLE_LABEL, (style_t){ COLOR_RGB(9, 9, 9), 0, ATTR_REVERSE });
    CHECK(theme_style(ROLE_LABEL).attr == ATTR_REVERSE, "mono attr");
    theme_clear_overrides();
}

static void quant_is(int level, uint32_t c, int is_fg, int on_def,
                     uint32_t want, const char *name)
{
    char buf[32];
    uint32_t got;

    theme_init(level);
    got = theme_quantize(c, is_fg, on_def, buf, sizeof buf);
    CHECK(got == want, "level %d %06x: got %08x want %08x", level,
          (unsigned)(c & 0xffffff), (unsigned)got, (unsigned)want);
    CHECK(strcmp(buf, name) == 0, "level %d %06x: '%s' want '%s'", level,
          (unsigned)(c & 0xffffff), buf, name);
}

static void test_quantize(void)
{
    uint32_t red = COLOR_RGB(0xe0, 0x6c, 0x75);

    theme_set("dark");
    quant_is(LEVEL_TRUE, red, 1, 1, red, "#e06c75");
    quant_is(LEVEL_256, red, 1, 1, COLOR_RGB(0xd7, 0x5f, 0x87), "#d75f87 (168)");
    quant_is(LEVEL_256, COLOR_RGB(0x80, 0x80, 0x80), 1, 1,
             COLOR_RGB(0x80, 0x80, 0x80), "#808080 (244)");
    quant_is(LEVEL_16, red, 1, 1, COLOR_RGB(0xff, 0, 0), "bright red");
    quant_is(LEVEL_8, red, 1, 1, COLOR_RGB(0xcd, 0, 0), "red");
    /* dark grey text on the default background is not black */
    quant_is(LEVEL_16, COLOR_RGB(0x1e, 0x22, 0x2a), 1, 1,
             COLOR_RGB(0x7f, 0x7f, 0x7f), "bright black");
    quant_is(LEVEL_16, COLOR_RGB(0x1e, 0x22, 0x2a), 1, 0,
             COLOR_RGB(0, 0, 0), "black");
    quant_is(LEVEL_NONE, red, 1, 1, COLOR_DEFAULT, "default");
    quant_is(LEVEL_TRUE, COLOR_DEFAULT, 0, 0, COLOR_DEFAULT, "default");
    theme_init(LEVEL_TRUE);
    CHECK(theme_quantize(red, 1, 1, NULL, 0) == red, "NULL name");
}

int main(void)
{
    theme_set("dark");
    test_format();
    test_round_trip();
    test_set_reset();
    test_quantize();
    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("ok   theme\n");
    return 0;
}
