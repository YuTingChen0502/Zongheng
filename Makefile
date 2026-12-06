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

.PHONY: all test itest clean gui
all: $(LIB) $(PROGS) $(TESTS) $(GUI_ALL)

$(BUILD)/zh-server: server/server.c $(LIB)
	$(CC) $(CPPFLAGS) $(CFLAGS) $< $(LIB) -o $@ $(LDFLAGS) $(LDLIBS)

# macOS ships only libncurses (already UTF-8 capable); Linux needs the wide variant.
ifeq ($(shell uname -s),Darwin)
CURSES  ?= -lncurses
else
CURSES  ?= -lncursesw
endif

PLAYBACK := client/playback.c client/playback.h client/ui.h

$(BUILD)/zh-client: client/client.c client/ui_curses.c $(PLAYBACK) $(LIB)
	$(CC) $(CPPFLAGS) $(CFLAGS) -Iclient client/client.c client/ui_curses.c client/playback.c $(LIB) -o $@ $(LDFLAGS) $(LDLIBS) $(CURSES)

# The replay tool reuses the ncurses interface; it supplies the ui.h functions itself.
$(BUILD)/zh-replay: tools/replay.c client/ui_curses.c $(PLAYBACK) $(LIB)
	$(CC) $(CPPFLAGS) $(CFLAGS) -Iclient tools/replay.c client/ui_curses.c client/playback.c $(LIB) -o $@ $(LDFLAGS) $(LDLIBS) $(CURSES)

# Graphical interface (raylib): `make gui` builds zh-gui and zh-replay-gui; `make` (all) builds them too when raylib is found.
# CI runs only `make test` and `make itest`, so it needs no raylib. raylib comes from pkg-config, else Homebrew/system paths.
GUI_SRC := $(wildcard client/gui/*.c)
GUI_DEP := $(GUI_SRC) $(wildcard client/gui/*.h) $(PLAYBACK) $(LIB)
RAYLIB_CFLAGS ?= $(shell pkg-config --cflags raylib 2>/dev/null || { test -d /opt/homebrew/include && echo -I/opt/homebrew/include; } || echo -I/usr/local/include)
RAYLIB_LIBS ?= $(shell pkg-config --libs raylib 2>/dev/null || { test -d /opt/homebrew/lib && echo -L/opt/homebrew/lib; } || echo -L/usr/local/lib; pkg-config --exists raylib 2>/dev/null || echo -lraylib)
ifeq ($(shell uname -s),Darwin)
RAYLIB_LIBS += -framework Cocoa -framework IOKit -framework OpenGL -framework CoreVideo -framework CoreAudio
else
RAYLIB_LIBS += -lm -ldl
endif
GUI_CFLAGS := $(CFLAGS)
# `make` builds the GUI only where raylib is installed, so a plain `make` works everywhere.
HAVE_RAYLIB := $(shell pkg-config --exists raylib 2>/dev/null && echo y || { for d in /opt/homebrew/include /usr/local/include /usr/include; do test -f $$d/raylib.h && echo y && break; done; })
GUI_ALL := $(if $(HAVE_RAYLIB),gui)

gui: $(BUILD)/zh-gui $(BUILD)/zh-replay-gui

$(BUILD)/zh-gui: client/client.c $(GUI_DEP)
	$(CC) $(CPPFLAGS) $(GUI_CFLAGS) -Iclient -Iclient/gui $(RAYLIB_CFLAGS) client/client.c client/playback.c $(GUI_SRC) $(LIB) -o $@ $(LDFLAGS) $(RAYLIB_LIBS) $(LDLIBS) -lm

$(BUILD)/zh-replay-gui: tools/replay.c $(GUI_DEP)
	$(CC) $(CPPFLAGS) $(GUI_CFLAGS) -Iclient -Iclient/gui $(RAYLIB_CFLAGS) tools/replay.c client/playback.c $(GUI_SRC) $(LIB) -o $@ $(LDFLAGS) $(RAYLIB_LIBS) $(LDLIBS) -lm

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
