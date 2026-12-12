# libFuzzer builds, run inside the container by tests/fuzz/docker-run.sh.
# Kept separate from the top-level Makefile so the normal build never needs
# clang or sanitizer runtimes.
FUZZ_CC     ?= clang-18
FUZZ_CFLAGS ?= -O1 -g -fsanitize=fuzzer,address,undefined \
               -fno-omit-frame-pointer -DFUZZ_LIBFUZZER -std=c11 -Isrc
OUT         ?= build/fuzz

# Everything except main.c: the layout harness links the panels and the UI
# modules because layout.c references them even when only parse/to_string run.
ALL_SRC := $(filter-out src/main.c,$(wildcard src/*.c))
GUARD_SRC := src/guard.c src/guard_rule.c src/guard_bg.c src/sigtab.c \
             src/proc.c src/procinfo.c src/cgroup.c src/util.c src/sysinfo.c
PROC_SRC := src/proc.c src/procinfo.c src/cgroup.c src/util.c src/cmdline.c \
            src/snapshot.c src/sysinfo.c

HDRS := $(wildcard src/*.h) $(wildcard tests/fuzz/*.h)

all: $(OUT)/fuzz_guard $(OUT)/fuzz_layout $(OUT)/fuzz_config $(OUT)/fuzz_proc

$(OUT)/fuzz_guard: tests/fuzz/fuzz_guard.c $(GUARD_SRC) $(HDRS)
	@mkdir -p $(OUT)
	$(FUZZ_CC) $(FUZZ_CFLAGS) -o $@ tests/fuzz/fuzz_guard.c $(GUARD_SRC)

$(OUT)/fuzz_layout: tests/fuzz/fuzz_layout.c $(ALL_SRC) $(HDRS)
	@mkdir -p $(OUT)
	$(FUZZ_CC) $(FUZZ_CFLAGS) -o $@ tests/fuzz/fuzz_layout.c $(ALL_SRC)

$(OUT)/fuzz_config: tests/fuzz/fuzz_config.c src/config.c src/config.h
	@mkdir -p $(OUT)
	$(FUZZ_CC) $(FUZZ_CFLAGS) -o $@ tests/fuzz/fuzz_config.c src/config.c

$(OUT)/fuzz_proc: tests/fuzz/fuzz_proc.c $(PROC_SRC) $(HDRS)
	@mkdir -p $(OUT)
	$(FUZZ_CC) $(FUZZ_CFLAGS) -o $@ tests/fuzz/fuzz_proc.c $(PROC_SRC)

clean:
	rm -rf $(OUT)

.PHONY: all clean
