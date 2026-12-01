BARE_HOME ?= ../..
BUILD ?= build
PROFILE ?= native
CC ?= cc
PYTHON ?= python3
CFLAGS ?= -O2 -g
PKG_CONFIG ?= pkg-config
EVENT_LIBS ?= $(shell $(PKG_CONFIG) --libs libevent)
CRYPTO_LIBS ?= $(shell $(PKG_CONFIG) --libs libcrypto)

override CPPFLAGS += -D_GNU_SOURCE -I$(BARE_HOME)/include -I$(BUILD) -I.
override CFLAGS += -std=c17 -Wall -Wextra -Wpedantic -Werror -pthread
override LDLIBS += $(EVENT_LIBS) $(CRYPTO_LIBS) -pthread -lm

BARE_LIB_DIR ?= $(abspath $(BUILD)/libbare)
BARE_LIB = $(BARE_LIB_DIR)/libbare.a
SOURCES = common.c identity.c issues.c api.c routes.c worker.c
GENERATED = $(BUILD)/contracts.gen.c $(BUILD)/migrations.gen.c
ifeq ($(PROFILE),api)
override CPPFLAGS += -DBARE_API_ONLY
else
SOURCES += web.c
GENERATED += $(BUILD)/assets.gen.c
endif
ifeq ($(TESTING),1)
override CPPFLAGS += -DBARE_TESTING
endif
OBJECTS = $(addprefix $(BUILD)/,$(SOURCES:.c=.o)) $(GENERATED:.c=.o)

.PHONY: all check test clean FORCE
all: $(BUILD)/app

$(BUILD):
	mkdir -p $@

$(BUILD)/contracts.gen.h $(BUILD)/contracts.gen.c &: contracts.json $(BARE_HOME)/tools/contracts.py | $(BUILD)
	$(PYTHON) $(BARE_HOME)/tools/contracts.py contracts.json $(BUILD)

$(BUILD)/migrations.gen.c: $(wildcard migrations/*.sql) $(BARE_HOME)/tools/embed.py | $(BUILD)
	$(PYTHON) $(BARE_HOME)/tools/embed.py $@ --migrations migrations

$(BUILD)/htmx/.sha256: $(BARE_HOME)/tools/dependencies.py $(BARE_HOME)/third_party/versions.json | $(BUILD)
	$(PYTHON) $(BARE_HOME)/tools/dependencies.py htmx $(BUILD)/htmx

TAILWIND ?= $(BARE_HOME)/tools/frontend/node_modules/.bin/tailwindcss
TAILWIND_STAMP = $(BARE_HOME)/tools/frontend/node_modules/.package-lock.json
$(TAILWIND_STAMP): $(BARE_HOME)/tools/frontend/package-lock.json
	npm --prefix $(BARE_HOME)/tools/frontend ci --no-audit --no-fund

$(BUILD)/app.css: assets/app.css $(wildcard templates/*.html) $(TAILWIND_STAMP) | $(BUILD)
	NODE_PATH=$(abspath $(BARE_HOME)/tools/frontend/node_modules) $(TAILWIND) -i assets/app.css -o $@ --minify

$(BUILD)/assets.gen.c: $(wildcard templates/*.html) $(BARE_HOME)/tools/embed.py $(BUILD)/app.css $(BUILD)/htmx/.sha256
	$(PYTHON) $(BARE_HOME)/tools/embed.py $@ --templates templates --css $(BUILD)/app.css --htmx $(BUILD)/htmx/htmx.js

$(BUILD)/%.o: %.c $(BUILD)/contracts.gen.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(DEPFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/%.gen.o: $(BUILD)/%.gen.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c $< -o $@

$(BARE_LIB): FORCE
	$(MAKE) -C $(BARE_HOME) BUILD=$(BARE_LIB_DIR) PROFILE=$(PROFILE) CC="$(CC)" CFLAGS="$(filter-out -std=c17 -Wall -Wextra -Wpedantic -Werror -pthread,$(CFLAGS))" $@

$(BUILD)/app: $(BUILD)/main.o $(OBJECTS) $(BARE_LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(LDLIBS) -o $@

$(BUILD)/app-test: $(BUILD)/tests.o $(OBJECTS) $(BARE_LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(LDLIBS) -o $@

check: $(BUILD)/app
	$(PYTHON) $(BARE_HOME)/tools/contracts.py contracts.json $(BUILD) --check
	$(BUILD)/app check
	$(BUILD)/app openapi > $(BUILD)/openapi.json

test: check $(BUILD)/app-test
	$(BUILD)/app-test

clean:
	rm -rf -- $(BUILD)

-include $(OBJECTS:.o=.d) $(BUILD)/main.d $(BUILD)/tests.d
