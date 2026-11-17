# 縱橫 build. `make` builds the shared library, `make test` runs unit tests,
# `make SAN=` builds without sanitizers (sanitizers are on by default while developing).
CC      ?= cc
SAN     ?= -fsanitize=address,undefined
CFLAGS  ?= -std=c11 -Wall -Wextra -Wpedantic -Wshadow -O1 -g $(SAN)
CPPFLAGS += -D_DEFAULT_SOURCE -D_POSIX_C_SOURCE=200809L -Icommon
LDFLAGS += $(SAN)
LDLIBS  += -lpthread

BUILD   := build
COMMON  := $(wildcard common/*.c)
OBJS    := $(COMMON:%.c=$(BUILD)/%.o)
LIB     := $(BUILD)/libzh.a
TESTS   := $(patsubst tests/%.c,$(BUILD)/%,$(wildcard tests/test_*.c))
PROGS   := $(BUILD)/zh-server $(BUILD)/zh-client $(BUILD)/zh-replay

.PHONY: all test itest clean
all: $(LIB) $(PROGS) $(TESTS)

$(BUILD)/zh-server: server/server.c $(LIB)
	$(CC) $(CPPFLAGS) $(CFLAGS) $< $(LIB) -o $@ $(LDFLAGS) $(LDLIBS)

# macOS ships only libncurses (already UTF-8 capable); Linux needs the wide variant.
ifeq ($(shell uname -s),Darwin)
CURSES  ?= -lncurses
else
CURSES  ?= -lncursesw
endif

$(BUILD)/zh-client: client/client.c client/ui_curses.c client/ui.h $(LIB)
	$(CC) $(CPPFLAGS) $(CFLAGS) -Iclient client/client.c client/ui_curses.c $(LIB) -o $@ $(LDFLAGS) $(LDLIBS) $(CURSES)

# The replay tool reuses the ncurses interface; it supplies the ui.h functions itself.
$(BUILD)/zh-replay: tools/replay.c client/ui_curses.c client/ui.h $(LIB)
	$(CC) $(CPPFLAGS) $(CFLAGS) -Iclient tools/replay.c client/ui_curses.c $(LIB) -o $@ $(LDFLAGS) $(LDLIBS) $(CURSES)

$(LIB): $(OBJS)
	$(AR) rcs $@ $^

$(BUILD)/%.o: %.c $(wildcard common/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

$(BUILD)/test_%: tests/test_%.c $(LIB) tests/check.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -Itests $< $(LIB) -o $@ $(LDFLAGS) $(LDLIBS)

test: $(TESTS)
	@set -e; for t in $(TESTS); do ./$$t; done

# Integration: a real server plus bot clients over TCP on this machine.
itest: $(PROGS)
	@sh tests/itest.sh

clean:
	rm -rf $(BUILD)
