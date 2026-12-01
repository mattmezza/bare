CC ?= cc
AR ?= ar
PYTHON ?= python3
PKG_CONFIG ?= pkg-config
BUILD ?= build
CFLAGS ?= -O2 -g
override CPPFLAGS += -D_GNU_SOURCE -Iinclude $(shell $(PKG_CONFIG) --cflags libevent)
override CFLAGS += -std=c17 -Wall -Wextra -Wpedantic -Werror -pthread
override LDLIBS += $(shell $(PKG_CONFIG) --libs libevent) -pthread
LIB_OBJECTS = $(addprefix $(BUILD)/,http.o server.o)

.PHONY: all check test clean
all: $(BUILD)/libbare.a $(BUILD)/embedded

$(BUILD):
	mkdir -p $@

$(BUILD)/%.o: src/%.c | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/libbare.a: $(LIB_OBJECTS)
	$(AR) rcs $@ $^

$(BUILD)/embedded: examples/embedded/main.c $(BUILD)/libbare.a
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $^ $(LDLIBS) -o $@

$(BUILD)/runtime-test: tests/runtime.c $(BUILD)/libbare.a
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $^ $(LDLIBS) -o $@

check: all
test: check $(BUILD)/runtime-test
	$(BUILD)/runtime-test
clean:
	rm -rf -- $(BUILD)

-include $(LIB_OBJECTS:.o=.d)
