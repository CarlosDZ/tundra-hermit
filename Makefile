CC = gcc
VERSION = $(shell grep '^version=' metapkg | cut -d= -f2)

TUNDRA_STD  = -std=c11
TUNDRA_DEFS = -D_GNU_SOURCE -DTUNDRA_HERMIT_VERSION=\"$(VERSION)\"
TUNDRA_INC  = -Isrc
TUNDRA_LIBS = -ltundra-conf -ltundra-tome

CONF_DEV ?= $(wildcard ../tundra-libconf)
TOME_DEV ?= $(wildcard ../tundra-libtome)
DEV_BUILDS   = $(foreach d,$(CONF_DEV) $(TOME_DEV),$(abspath $(d))/build)
TUNDRA_INC  += $(foreach d,$(CONF_DEV) $(TOME_DEV),-I$(d)/include)
TUNDRA_LIBS := $(DEV_BUILDS:%=-L%) $(DEV_BUILDS:%=-Wl,-rpath-link,%) \
               $(TUNDRA_LIBS)
TEST_RPATH   = $(DEV_BUILDS:%=-Wl,-rpath,%)
empty :=
TEST_ENV = $(if $(DEV_BUILDS),LD_LIBRARY_PATH=$(subst $(empty) ,:,$(strip $(DEV_BUILDS))))

CFLAGS ?= -Wall -Wextra -O2

TARGET = hermit

BUILD = build
SRCS = $(wildcard src/*.c)
HDRS = $(wildcard src/*.h)
OBJS = $(SRCS:src/%.c=$(BUILD)/%.o)
DEPS = $(OBJS:.o=.d)

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJS) $(TUNDRA_LIBS)

$(BUILD)/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(TUNDRA_STD) $(CPPFLAGS) $(CFLAGS) $(TUNDRA_INC) $(TUNDRA_DEFS) \
		-MMD -MP -c $< -o $@

-include $(DEPS)

$(OBJS): Makefile metapkg

clean:
	rm -rf $(BUILD) $(TARGET)

TEST_BUILD = $(BUILD)/test
UNIT_FLAGS = -g -fsanitize=address,undefined -fno-omit-frame-pointer
UNIT_TESTS = $(patsubst tests/unit/%.c,$(TEST_BUILD)/unit/%,$(wildcard tests/unit/*.c))

$(TEST_BUILD)/unit/%: tests/unit/%.c $(wildcard tests/unit/*.h) $(SRCS) $(HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(TUNDRA_STD) $(CFLAGS) $(UNIT_FLAGS) $(TUNDRA_INC) -Itests/unit \
		$(TUNDRA_DEFS) -o $@ $< $(TUNDRA_LIBS) $(TEST_RPATH)

check-unit: $(UNIT_TESTS)
	@rc=0; for t in $(UNIT_TESTS); do echo "# $$t"; $$t || rc=1; done; \
		exit $$rc

PTY_TESTS = $(patsubst tests/pty/%.c,$(TEST_BUILD)/pty/%,$(wildcard tests/pty/*.c))

$(TEST_BUILD)/pty/%: tests/pty/%.c tests/pty/pty.h tests/unit/test.h
	@mkdir -p $(dir $@)
	$(CC) $(TUNDRA_STD) $(CFLAGS) -Itests/unit $(TUNDRA_DEFS) -o $@ $<

check: check-unit $(TARGET) $(PTY_TESTS)
	@$(TEST_ENV) sh tests/sys/run.sh
	@rc=0; for t in $(PTY_TESTS); do echo "# $$t"; $(TEST_ENV) $$t || rc=1; \
		done; exit $$rc

.PHONY: all install uninstall clean check check-unit

PREFIX ?= /usr
DESTDIR ?=

install: $(TARGET)
	install -Dm755 $(TARGET) $(DESTDIR)$(PREFIX)/bin/$(TARGET)
	install -Dm644 -t $(DESTDIR)$(PREFIX)/share/tundra/hermit/complete \
		complete/*
	install -Dm644 LICENSE $(DESTDIR)$(PREFIX)/share/licenses/tundra-hermit/LICENSE

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/$(TARGET)
	rm -rf $(DESTDIR)$(PREFIX)/share/tundra/hermit
	rm -rf $(DESTDIR)$(PREFIX)/share/licenses/tundra-hermit
