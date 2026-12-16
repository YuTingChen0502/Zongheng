# 縱橫 build. `make` builds everything (the GUI only where raylib is found), `make test` runs the
# unit tests, `make itest` the integration tests, `make SAN=` builds without sanitizers.
#
# Layout (see README):
#   src/core    rules engine and the pure parts around it (map, params, rng, sha256, cmdlog)
#   src/net     framing, wire protocol, sockets
#   src/server  zh-server
#   src/client  zh-client (bot mode included)
#   src/ui      ui.h seam, playback, curses/ and gui/ front ends
#   tools       zh-replay, zh-sim (balance simulator), zh-lab (parameter sandbox, raylib)
CC      ?= cc
SAN     ?= -fsanitize=address,undefined
CFLAGS  ?= -std=c11 -Wall -Wextra -Wpedantic -Wshadow -O1 -g $(SAN)
CPPFLAGS += -D_DEFAULT_SOURCE -D_DARWIN_C_SOURCE -D_POSIX_C_SOURCE=200809L -Isrc/core -Isrc/net
LDFLAGS += $(SAN)
LDLIBS  += -lpthread

BUILD   := build
LIBSRC  := $(wildcard src/core/*.c src/net/*.c)
LIBHDR  := $(wildcard src/core/*.h src/net/*.h)
OBJS    := $(LIBSRC:%.c=$(BUILD)/%.o)
LIB     := $(BUILD)/libzh.a
TESTS   := $(patsubst tests/unit/%.c,$(BUILD)/%,$(wildcard tests/unit/test_*.c))
PROGS   := $(BUILD)/zh-server $(BUILD)/zh-client $(BUILD)/zh-replay $(BUILD)/zh-sim

SERVER_SRC := $(wildcard src/server/*.c)
CLIENT_SRC := $(wildcard src/client/*.c)
UI_CPPFLAGS := -Isrc/ui -Isrc/client
PLAYBACK := src/ui/playback.c
UI_DEP   := $(PLAYBACK) $(wildcard src/ui/*.h)

# macOS ships only libncurses (already UTF-8 capable); Linux needs the wide variant.
ifeq ($(shell uname -s),Darwin)
CURSES  ?= -lncurses
else
CURSES  ?= -lncursesw
endif
CURSES_SRC := $(wildcard src/ui/curses/*.c)

# Graphical interface (raylib): `make gui` builds zh-gui, zh-replay-gui and zh-lab; `make` builds them too when
# raylib is found. CI runs only `make test` and `make itest`, so it needs no raylib.
GUI_SRC := $(wildcard src/ui/gui/*.c)
GUI_DEP := $(GUI_SRC) $(wildcard src/ui/gui/*.h) $(UI_DEP) $(LIB)
RAYLIB_CFLAGS ?= $(shell pkg-config --cflags raylib 2>/dev/null || { test -d /opt/homebrew/include && echo -I/opt/homebrew/include; } || echo -I/usr/local/include)
RAYLIB_LIBS ?= $(shell pkg-config --libs raylib 2>/dev/null || { test -d /opt/homebrew/lib && echo -L/opt/homebrew/lib; } || echo -L/usr/local/lib; pkg-config --exists raylib 2>/dev/null || echo -lraylib)
ifeq ($(shell uname -s),Darwin)
RAYLIB_LIBS += -framework Cocoa -framework IOKit -framework OpenGL -framework CoreVideo -framework CoreAudio
else
RAYLIB_LIBS += -lm -ldl
endif
HAVE_RAYLIB := $(shell pkg-config --exists raylib 2>/dev/null && echo y || { for d in /opt/homebrew/include /usr/local/include /usr/include; do test -f $$d/raylib.h && echo y && break; done; })
GUI_ALL := $(if $(HAVE_RAYLIB),gui)

.PHONY: all test itest gui format clean
all: $(LIB) $(PROGS) $(TESTS) $(GUI_ALL)

$(BUILD)/zh-server: $(SERVER_SRC) src/server/server.h $(LIB)
	$(CC) $(CPPFLAGS) $(CFLAGS) -Isrc/server $(SERVER_SRC) $(LIB) -o $@ $(LDFLAGS) $(LDLIBS)

$(BUILD)/zh-client: $(CLIENT_SRC) $(wildcard src/client/*.h) $(CURSES_SRC) $(UI_DEP) $(LIB)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(UI_CPPFLAGS) $(CLIENT_SRC) $(CURSES_SRC) $(PLAYBACK) $(LIB) -o $@ $(LDFLAGS) $(LDLIBS) $(CURSES)

# The replay tool reuses an interface; it supplies the ui.h functions itself.
$(BUILD)/zh-replay: tools/replay.c $(CURSES_SRC) $(UI_DEP) $(LIB)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(UI_CPPFLAGS) tools/replay.c $(CURSES_SRC) $(PLAYBACK) $(LIB) -o $@ $(LDFLAGS) $(LDLIBS) $(CURSES)

# Balance simulator: bots straight through the engine, no network (see tools/sim.c).
$(BUILD)/zh-sim: tools/sim.c $(PLAYBACK) $(UI_DEP) $(LIB)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(UI_CPPFLAGS) tools/sim.c $(PLAYBACK) $(LIB) -o $@ $(LDFLAGS) $(LDLIBS)

gui: $(BUILD)/zh-gui $(BUILD)/zh-replay-gui $(BUILD)/zh-lab

$(BUILD)/zh-gui: $(CLIENT_SRC) $(wildcard src/client/*.h) $(GUI_DEP)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(UI_CPPFLAGS) -Isrc/ui/gui $(RAYLIB_CFLAGS) $(CLIENT_SRC) $(PLAYBACK) $(GUI_SRC) $(LIB) -o $@ $(LDFLAGS) $(RAYLIB_LIBS) $(LDLIBS) -lm

$(BUILD)/zh-replay-gui: tools/replay.c $(GUI_DEP)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(UI_CPPFLAGS) -Isrc/ui/gui $(RAYLIB_CFLAGS) tools/replay.c $(PLAYBACK) $(GUI_SRC) $(LIB) -o $@ $(LDFLAGS) $(RAYLIB_LIBS) $(LDLIBS) -lm

# Parameter sandbox: seat A against bots, parameters tuned live and saved (see tools/lab.c).
$(BUILD)/zh-lab: tools/lab.c $(GUI_DEP)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(UI_CPPFLAGS) -Isrc/ui/gui $(RAYLIB_CFLAGS) tools/lab.c $(PLAYBACK) $(GUI_SRC) $(LIB) -o $@ $(LDFLAGS) $(RAYLIB_LIBS) $(LDLIBS) -lm

$(LIB): $(OBJS)
	$(AR) rcs $@ $^

$(BUILD)/%.o: %.c $(LIBHDR)
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

$(BUILD)/test_%: tests/unit/test_%.c $(LIB) tests/unit/check.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -Itests/unit $< $(LIB) -o $@ $(LDFLAGS) $(LDLIBS)

test: $(TESTS)
	@set -e; for t in $(TESTS); do ./$$t; done

# Integration: a real server plus bot clients over TCP on this machine.
itest: $(PROGS)
	@sh tests/integration/itest.sh

# Reformat every C file with .clang-format (needs clang-format).
format:
	clang-format -i $(wildcard src/*/*.c src/*/*.h src/ui/*/*.c src/ui/*/*.h tools/*.c tests/unit/*.c tests/unit/*.h)

clean:
	rm -rf $(BUILD)
