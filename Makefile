CC ?= cc
AR ?= ar
PYTHON ?= python3
PKG_CONFIG ?= pkg-config
BUILD ?= build
CFLAGS ?= -O2 -g
override CPPFLAGS += -D_GNU_SOURCE -Iinclude -I$(BUILD)/deps/sqlite -I$(BUILD)/deps/yyjson $(shell $(PKG_CONFIG) --cflags libevent libcrypto)
override CFLAGS += -std=c17 -Wall -Wextra -Wpedantic -Werror -pthread
override LDLIBS += $(shell $(PKG_CONFIG) --libs libevent libcrypto) -pthread
LIB_OBJECTS = $(addprefix $(BUILD)/,http.o server.o db.o sqlite3.o contract.o yyjson.o jobs.o)
ifneq ($(PROFILE),api)
LIB_OBJECTS += $(BUILD)/html.o
endif

.PHONY: all check test clean
all: $(BUILD)/libbare.a $(BUILD)/embedded

$(BUILD):
	mkdir -p $@

$(BUILD)/%.o: src/%.c | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/deps/sqlite/.sha256: tools/dependencies.py third_party/versions.json | $(BUILD)
	$(PYTHON) tools/dependencies.py sqlite $(BUILD)/deps/sqlite

$(BUILD)/deps/yyjson/.sha256: tools/dependencies.py third_party/versions.json | $(BUILD)
	$(PYTHON) tools/dependencies.py yyjson $(BUILD)/deps/yyjson

$(BUILD)/contract.o: $(BUILD)/deps/yyjson/.sha256
$(BUILD)/yyjson.o: $(BUILD)/deps/yyjson/.sha256
	$(CC) $(CPPFLAGS) $(CFLAGS) -Wno-error -c $(BUILD)/deps/yyjson/yyjson.c -o $@

$(BUILD)/db.o: $(BUILD)/deps/sqlite/.sha256
$(BUILD)/sqlite3.o: $(BUILD)/deps/sqlite/.sha256
	$(CC) $(CPPFLAGS) $(CFLAGS) -Wno-error -DSQLITE_THREADSAFE=2 -DSQLITE_OMIT_LOAD_EXTENSION \
	    -DSQLITE_DQS=0 -DSQLITE_DEFAULT_WAL_SYNCHRONOUS=2 -c $(BUILD)/deps/sqlite/sqlite3.c -o $@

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
