CC      ?= cc
CFLAGS  ?= -O2 -Wall -Wextra -std=c11
LDFLAGS ?=

mtop: mtop.c
	$(CC) $(CFLAGS) -o $@ mtop.c $(LDFLAGS)

clean:
	rm -f mtop

install: mtop
	install -Dm755 mtop $(DESTDIR)$(HOME)/.local/bin/mtop

.PHONY: clean install
