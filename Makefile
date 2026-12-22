CC      ?= cc
# -Werror is not in the default CFLAGS: a newer compiler on the user's
# machine may add warnings, and that must not break the build. Development
# builds use: make CFLAGS="-O2 -Wall -Wextra -Werror -std=c11"
CFLAGS  ?= -O2 -Wall -Wextra -std=c11
PREFIX  ?= /usr/local
BINDIR  ?= $(PREFIX)/bin
MANDIR  ?= $(PREFIX)/share/man
DESTDIR ?=
LDFLAGS ?=

SRC := $(wildcard src/*.c)
OBJ := $(patsubst src/%.c,build/%.o,$(SRC))

# Normal binary. `BIN` only selects what `make test` runs, so
# `make test BIN=./mtop-debug` uses the sanitizer build without clashing
# with the mtop-debug target below.
PROG := mtop
BIN ?= $(PROG)
TESTBIN := $(patsubst ./%,%,$(BIN))

DEBUG_CFLAGS ?= -O0 -g -fsanitize=address,undefined -fno-omit-frame-pointer
DEBUG_OBJ := $(patsubst src/%.c,build/debug/%.o,$(SRC))

# Unit tests are small C programs with their own main(), linked against the
# modules under test. `make test BIN=./mtop-debug` builds them with the same
# sanitizer flags and in a separate directory so the two builds never clash.
UNIT_SRC := src/util.c src/sysinfo.c src/proc.c src/procinfo.c src/cgroup.c src/snapshot.c src/cmdline.c src/netproc.c src/container.c
ifeq ($(TESTBIN),mtop-debug)
UNIT_CFLAGS := $(CFLAGS) $(DEBUG_CFLAGS) -Isrc
UNIT_DIR := build/unit-debug
else
UNIT_CFLAGS := $(CFLAGS) -Isrc
UNIT_DIR := build/unit
endif
UNIT_BINS := $(UNIT_DIR)/test_config $(UNIT_DIR)/test_cores \
             $(UNIT_DIR)/test_proc $(UNIT_DIR)/test_procinfo $(UNIT_DIR)/test_robust \
             $(UNIT_DIR)/test_cmdline $(UNIT_DIR)/test_util \
             $(UNIT_DIR)/test_tree $(UNIT_DIR)/test_view $(UNIT_DIR)/test_snapshot \
             $(UNIT_DIR)/test_watch $(UNIT_DIR)/test_sigtab $(UNIT_DIR)/test_guard \
             $(UNIT_DIR)/test_sysstats $(UNIT_DIR)/test_output \
             $(UNIT_DIR)/test_layout $(UNIT_DIR)/test_term $(UNIT_DIR)/test_theme \
             $(UNIT_DIR)/test_fuzz $(UNIT_DIR)/test_profile $(UNIT_DIR)/test_netproc \
             $(UNIT_DIR)/test_container
UNIT_HDRS := $(wildcard src/*.h)

all: $(PROG)

$(PROG): $(OBJ)
	$(CC) $(CFLAGS) -o $@ $(OBJ) $(LDFLAGS)

build/%.o: src/%.c
	@mkdir -p build
	$(CC) $(CFLAGS) -MMD -MP -c -o $@ $<

-include $(OBJ:.o=.d)

debug: mtop-debug

mtop-debug: $(DEBUG_OBJ)
	$(CC) $(CFLAGS) $(DEBUG_CFLAGS) -o $@ $(DEBUG_OBJ) $(LDFLAGS)

build/debug/%.o: src/%.c
	@mkdir -p build/debug
	$(CC) $(CFLAGS) $(DEBUG_CFLAGS) -MMD -MP -c -o $@ $<

-include $(DEBUG_OBJ:.o=.d)

$(UNIT_DIR)/test_config: tests/unit/test_config.c src/config.c src/profile.c src/config.h
	@mkdir -p $(UNIT_DIR)
	$(CC) $(UNIT_CFLAGS) -o $@ tests/unit/test_config.c src/config.c src/profile.c

$(UNIT_DIR)/test_profile: tests/unit/test_profile.c src/profile.c src/config.c $(UNIT_HDRS)
	@mkdir -p $(UNIT_DIR)
	$(CC) $(UNIT_CFLAGS) -o $@ tests/unit/test_profile.c src/profile.c src/config.c

$(UNIT_DIR)/test_cores: tests/unit/test_cores.c $(UNIT_SRC) $(UNIT_HDRS)
	@mkdir -p $(UNIT_DIR)
	$(CC) $(UNIT_CFLAGS) -o $@ tests/unit/test_cores.c $(UNIT_SRC)

$(UNIT_DIR)/test_proc: tests/unit/test_proc.c src/proc.c src/procinfo.c src/cgroup.c src/util.c src/container.c $(UNIT_HDRS)
	@mkdir -p $(UNIT_DIR)
	$(CC) $(UNIT_CFLAGS) -o $@ tests/unit/test_proc.c src/proc.c src/procinfo.c src/cgroup.c src/util.c src/container.c

$(UNIT_DIR)/test_cmdline: tests/unit/test_cmdline.c src/cmdline.c src/util.c $(UNIT_HDRS)
	@mkdir -p $(UNIT_DIR)
	$(CC) $(UNIT_CFLAGS) -o $@ tests/unit/test_cmdline.c src/cmdline.c src/util.c

$(UNIT_DIR)/test_util: tests/unit/test_util.c src/util.c $(UNIT_HDRS)
	@mkdir -p $(UNIT_DIR)
	$(CC) $(UNIT_CFLAGS) -o $@ tests/unit/test_util.c src/util.c

$(UNIT_DIR)/test_robust: tests/unit/test_robust.c src/proc.c src/procinfo.c src/cgroup.c src/util.c src/container.c $(UNIT_HDRS)
	@mkdir -p $(UNIT_DIR)
	$(CC) $(UNIT_CFLAGS) -o $@ tests/unit/test_robust.c src/proc.c src/procinfo.c src/cgroup.c src/util.c src/container.c

$(UNIT_DIR)/test_view: tests/unit/test_view.c src/view.c src/watch.c src/cmdline.c src/procinfo.c src/cgroup.c src/proc.c src/util.c src/container.c $(UNIT_HDRS)
	@mkdir -p $(UNIT_DIR)
	$(CC) $(UNIT_CFLAGS) -o $@ tests/unit/test_view.c src/view.c src/watch.c src/cmdline.c src/procinfo.c src/cgroup.c src/proc.c src/util.c src/container.c

$(UNIT_DIR)/test_snapshot: tests/unit/test_snapshot.c src/snapshot.c src/sysinfo.c src/proc.c src/procinfo.c src/cgroup.c src/cmdline.c src/netproc.c src/util.c src/container.c $(UNIT_HDRS)
	@mkdir -p $(UNIT_DIR)
	$(CC) $(UNIT_CFLAGS) -o $@ tests/unit/test_snapshot.c src/snapshot.c src/sysinfo.c src/proc.c src/procinfo.c src/cgroup.c src/cmdline.c src/netproc.c src/util.c src/container.c

$(UNIT_DIR)/test_tree: tests/unit/test_tree.c src/tree.c src/view.c src/watch.c $(UNIT_SRC) $(UNIT_HDRS)
	@mkdir -p $(UNIT_DIR)
	$(CC) $(UNIT_CFLAGS) -o $@ tests/unit/test_tree.c src/tree.c src/view.c src/watch.c $(UNIT_SRC)

$(UNIT_DIR)/test_watch: tests/unit/test_watch.c src/watch.c $(UNIT_SRC) $(UNIT_HDRS)
	@mkdir -p $(UNIT_DIR)
	$(CC) $(UNIT_CFLAGS) -o $@ tests/unit/test_watch.c src/watch.c $(UNIT_SRC)

$(UNIT_DIR)/test_sigtab: tests/unit/test_sigtab.c src/sigtab.c $(UNIT_HDRS)
	@mkdir -p $(UNIT_DIR)
	$(CC) $(UNIT_CFLAGS) -o $@ tests/unit/test_sigtab.c src/sigtab.c

$(UNIT_DIR)/test_guard: tests/unit/test_guard.c src/guard.c src/guard_rule.c src/guard_bg.c src/sigtab.c src/proc.c src/procinfo.c src/cgroup.c src/netproc.c src/util.c src/sysinfo.c src/container.c $(UNIT_HDRS)
	@mkdir -p $(UNIT_DIR)
	$(CC) $(UNIT_CFLAGS) -o $@ tests/unit/test_guard.c src/guard.c src/guard_rule.c src/guard_bg.c src/sigtab.c src/proc.c src/procinfo.c src/cgroup.c src/netproc.c src/util.c src/sysinfo.c src/container.c

$(UNIT_DIR)/test_sysstats: tests/unit/test_sysstats.c src/sysstats.c src/hist.c src/cgroup.c src/procinfo.c src/proc.c src/util.c src/sysinfo.c src/container.c $(UNIT_HDRS)
	@mkdir -p $(UNIT_DIR)
	$(CC) $(UNIT_CFLAGS) -o $@ tests/unit/test_sysstats.c src/sysstats.c src/hist.c src/cgroup.c src/procinfo.c src/proc.c src/util.c src/sysinfo.c src/container.c

$(UNIT_DIR)/test_output: tests/unit/test_output.c src/output.c src/columns.c src/theme.c src/format.c src/view.c src/watch.c src/term.c $(UNIT_SRC) $(UNIT_HDRS)
	@mkdir -p $(UNIT_DIR)
	$(CC) $(UNIT_CFLAGS) -o $@ tests/unit/test_output.c src/output.c src/columns.c src/theme.c src/format.c src/view.c src/watch.c src/term.c $(UNIT_SRC)
$(UNIT_DIR)/test_term: tests/unit/test_term.c src/term.c src/config.c src/profile.c $(UNIT_HDRS)
	@mkdir -p $(UNIT_DIR)
	$(CC) $(UNIT_CFLAGS) -o $@ tests/unit/test_term.c src/term.c src/config.c src/profile.c
$(UNIT_DIR)/test_theme: tests/unit/test_theme.c src/theme.c src/term.c src/config.c src/profile.c $(UNIT_HDRS)
	@mkdir -p $(UNIT_DIR)
	$(CC) $(UNIT_CFLAGS) -o $@ tests/unit/test_theme.c src/theme.c src/term.c src/config.c src/profile.c
# The layout needs the panels, and they need most of the program: link
# every module except main.c.
LAYOUT_TEST_SRC := $(filter-out src/main.c,$(SRC))
$(UNIT_DIR)/test_layout: tests/unit/test_layout.c $(LAYOUT_TEST_SRC) $(UNIT_HDRS)
	@mkdir -p $(UNIT_DIR)
	$(CC) $(UNIT_CFLAGS) -o $@ tests/unit/test_layout.c $(LAYOUT_TEST_SRC)

# Portable fuzz regression replay: feeds tests/fuzz/corpus and regressions
# through the same functions libFuzzer uses. No clang required.
FUZZ_SRC := tests/fuzz/replay.c tests/fuzz/fuzz_guard.c \
            tests/fuzz/fuzz_layout.c tests/fuzz/fuzz_config.c \
            tests/fuzz/fuzz_proc.c
$(UNIT_DIR)/test_fuzz: $(FUZZ_SRC) $(LAYOUT_TEST_SRC) $(UNIT_HDRS)
	@mkdir -p $(UNIT_DIR)
	$(CC) $(UNIT_CFLAGS) -o $@ $(FUZZ_SRC) $(LAYOUT_TEST_SRC)

$(UNIT_DIR)/guard_hog: tests/guard_hog.c
	@mkdir -p $(UNIT_DIR)
	$(CC) $(UNIT_CFLAGS) -o $@ $<

test: $(TESTBIN) $(UNIT_BINS) $(UNIT_DIR)/guard_hog
	@BIN="$(TESTBIN)" sh tests/man.sh
	@BIN="$(TESTBIN)" sh tests/timeline.sh
	@BIN="$(TESTBIN)" sh tests/compare.sh
	@BIN="$(TESTBIN)" sh tests/run.sh
	@BIN="$(TESTBIN)" GUARD_HOG="$(UNIT_DIR)/guard_hog" sh tests/guard.sh
	@set -e; for t in $(UNIT_BINS); do echo "== $$t"; ./$$t; done

build/bench_guard: tests/bench_guard.c src/guard.c src/guard_rule.c src/guard_bg.c src/sigtab.c src/proc.c src/procinfo.c src/cgroup.c src/netproc.c src/util.c src/sysinfo.c src/container.c $(UNIT_HDRS)
	@mkdir -p build
	$(CC) $(CFLAGS) -Isrc -o $@ tests/bench_guard.c src/guard.c src/guard_rule.c src/guard_bg.c src/sigtab.c src/proc.c src/procinfo.c src/cgroup.c src/netproc.c src/util.c src/sysinfo.c src/container.c

bench-guard: build/bench_guard
	./build/bench_guard

static:
	@ARCH="$(ARCH)" sh scripts/build-static.sh

# libFuzzer in a throwaway container (needs Docker and clang 18 inside it).
FUZZ_TIME ?= 60
fuzz:
	@FUZZ_TIME="$(FUZZ_TIME)" sh tests/fuzz/docker-run.sh

clean:
	rm -f $(PROG) mtop-debug
	rm -rf build

install: $(PROG)
	install -d "$(DESTDIR)$(BINDIR)" "$(DESTDIR)$(MANDIR)/man1"
	install -m755 $(PROG) "$(DESTDIR)$(BINDIR)/$(PROG)"
	install -m644 docs/mtop.1 "$(DESTDIR)$(MANDIR)/man1/mtop.1"

uninstall:
	rm -f "$(DESTDIR)$(BINDIR)/$(PROG)" "$(DESTDIR)$(MANDIR)/man1/mtop.1"

dist:
	@sh scripts/dist.sh

deb:
	@sh packaging/deb/build-deb.sh

rpm:
	@sh packaging/rpm/build-rpm.sh

.PHONY: all clean install uninstall debug test static dist deb rpm bench-guard fuzz

$(UNIT_DIR)/test_procinfo: tests/unit/test_procinfo.c src/proc.c src/procinfo.c src/cgroup.c src/util.c src/container.c $(UNIT_HDRS)
	@mkdir -p $(UNIT_DIR)
	$(CC) $(UNIT_CFLAGS) -o $@ tests/unit/test_procinfo.c src/proc.c src/procinfo.c src/cgroup.c src/util.c src/container.c

$(UNIT_DIR)/test_netproc: tests/unit/test_netproc.c src/netproc.c src/util.c $(UNIT_HDRS)
	@mkdir -p $(UNIT_DIR)
	$(CC) $(UNIT_CFLAGS) -o $@ tests/unit/test_netproc.c src/netproc.c src/util.c

$(UNIT_DIR)/test_container: tests/unit/test_container.c src/container.c src/util.c $(UNIT_HDRS)
	@mkdir -p $(UNIT_DIR)
	$(CC) $(UNIT_CFLAGS) -o $@ tests/unit/test_container.c src/container.c src/util.c

build/bench_data: tests/bench_data.c $(UNIT_SRC) $(UNIT_HDRS)
	@mkdir -p build
	$(CC) $(CFLAGS) -Isrc -o $@ tests/bench_data.c $(UNIT_SRC)

bench-data: build/bench_data
	./build/bench_data

build/bench_sysstats: tests/bench_sysstats.c $(UNIT_SRC) src/sysstats.c src/hist.c $(UNIT_HDRS)
	@mkdir -p build
	$(CC) $(CFLAGS) -Isrc -o $@ tests/bench_sysstats.c $(UNIT_SRC) src/sysstats.c src/hist.c

bench-sysstats: build/bench_sysstats
	./build/bench_sysstats

.PHONY: bench-data bench-sysstats
