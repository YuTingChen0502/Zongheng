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

.PHONY: all test clean
all: $(LIB) $(TESTS)

$(LIB): $(OBJS)
	$(AR) rcs $@ $^

$(BUILD)/%.o: %.c $(wildcard common/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

$(BUILD)/test_%: tests/test_%.c $(LIB) tests/check.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -Itests $< $(LIB) -o $@ $(LDFLAGS) $(LDLIBS)

test: $(TESTS)
	@set -e; for t in $(TESTS); do ./$$t; done

clean:
	rm -rf $(BUILD)
