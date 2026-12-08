CC      ?= cc
CFLAGS  ?= -O2 -Wall -Wextra -std=c11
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

test: $(TESTBIN)
	@BIN="$(TESTBIN)" sh tests/run.sh

static:
	@sh scripts/build-static.sh

clean:
	rm -f $(PROG) mtop-debug
	rm -rf build

install: $(PROG)
	install -Dm755 $(PROG) $(DESTDIR)$(HOME)/.local/bin/$(PROG)

.PHONY: all clean install debug test static
