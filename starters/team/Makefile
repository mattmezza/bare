BARE_HOME ?= ../..
BUILD ?= build
PROFILE ?= native
CC ?= cc
PYTHON ?= python3
CFLAGS ?= -O2 -g
PKG_CONFIG ?= pkg-config
ifneq ($(filter 1,$(TLS) $(NETWORK)),)
TLS_LIBS ?= $(shell $(PKG_CONFIG) --libs libssl)
endif
CRYPTO_LIBS ?= $(shell $(PKG_CONFIG) --libs libcrypto)

override CPPFLAGS += -D_GNU_SOURCE -I$(BARE_HOME)/include -I$(BUILD) -I.
override CFLAGS += -std=c17 -Wall -Wextra -Wpedantic -Werror -pthread
ifeq ($(IMAGES),1)
IMAGE_LIBS ?= $(shell $(PKG_CONFIG) --libs $(if $(filter -static,$(LDFLAGS)),--static) libpng libjpeg)
endif
override LDLIBS += $(IMAGE_LIBS) $(TLS_LIBS) $(CRYPTO_LIBS) -pthread -lm

BARE_LIB_DIR ?= $(abspath $(BUILD)/libbare)
BARE_LIB = $(BARE_LIB_DIR)/libbare.a
SOURCES = common.c settings.c rate.c audit.c identity.c invite_mail.c mail_templates.c mail_capture.c issues.c api.c files.c attachments.c storage_jobs.c routes.c worker.c schedules.c workspace_controls.c data_jobs.c $(wildcard features/*/*.c)
GENERATED = $(BUILD)/contracts.gen.c $(BUILD)/migrations.gen.c $(BUILD)/mail.gen.c
MIGRATIONS = $(wildcard migrations/*.sql migrations/steps.json)
TEMPLATES = $(wildcard templates/*.html features/*/*.html)
MAIL_TEMPLATES = $(wildcard mail_templates/*/*/*)
ifeq ($(PROFILE),api)
override CPPFLAGS += -DBARE_API_ONLY
else
SOURCES += web.c admin.c
GENERATED += $(BUILD)/assets.gen.c
endif
ifeq ($(DEV),1)
ifneq ($(PROFILE),native)
$(error DEV=1 requires the native profile)
endif
SOURCES += dev.c
override CPPFLAGS += -DBARE_DEV -I$(BARE_HOME)/tools/scaffolds/reload
endif
ifeq ($(TESTING),1)
ifeq ($(PROFILE),static)
$(error TESTING=1 is unavailable in the static profile)
endif
override CPPFLAGS += -DBARE_TESTING
endif
OBJECTS = $(addprefix $(BUILD)/,$(SOURCES:.c=.o)) $(GENERATED:.c=.o)

.PHONY: all check test clean FORCE
all: $(BUILD)/app

$(BUILD):
	mkdir -p $@

$(BUILD)/configuration: FORCE | $(BUILD)
	@printf '%s\n' '$(PROFILE)' '$(TLS)' '$(NETWORK)' '$(IMAGES)' '$(DEV)' '$(TESTING)' '$(CC)' '$(CFLAGS)' '$(CPPFLAGS)' '$(LDFLAGS)' '$(LDLIBS)' > $@.tmp
	@cmp -s $@.tmp $@ && rm $@.tmp || mv $@.tmp $@

$(BUILD)/templates.list: FORCE | $(BUILD)
	@printf '%s\n' $(TEMPLATES) > $@.tmp
	@cmp -s $@.tmp $@ && rm $@.tmp || mv $@.tmp $@

$(BUILD)/migrations.list: FORCE | $(BUILD)
	@printf '%s\n' $(MIGRATIONS) > $@.tmp
	@cmp -s $@.tmp $@ && rm $@.tmp || mv $@.tmp $@

$(BUILD)/mail.list: FORCE | $(BUILD)
	@printf '%s\n' $(MAIL_TEMPLATES) > $@.tmp
	@cmp -s $@.tmp $@ && rm $@.tmp || mv $@.tmp $@

$(BUILD)/objects.list: FORCE | $(BUILD)
	@printf '%s\n' $(OBJECTS) > $@.tmp
	@cmp -s $@.tmp $@ && rm $@.tmp || mv $@.tmp $@

$(BUILD)/contracts.gen.h $(BUILD)/contracts.gen.c &: contracts.json $(BARE_HOME)/tools/contracts.py | $(BUILD)
	$(PYTHON) $(BARE_HOME)/tools/contracts.py contracts.json $(BUILD)

$(BUILD)/migrations.gen.c: $(BUILD)/migrations.list $(MIGRATIONS) $(BARE_HOME)/tools/embed.py | $(BUILD)
	$(PYTHON) $(BARE_HOME)/tools/embed.py $@ --migrations migrations

$(BUILD)/mail.gen.c: $(BUILD)/mail.list $(MAIL_TEMPLATES) $(BARE_HOME)/tools/embed.py | $(BUILD)
	$(PYTHON) $(BARE_HOME)/tools/embed.py $@ --mail mail_templates

$(BUILD)/htmx/.sha256: $(BARE_HOME)/tools/dependencies.py $(BARE_HOME)/third_party/versions.json | $(BUILD)
	$(PYTHON) $(BARE_HOME)/tools/dependencies.py htmx $(BUILD)/htmx

TAILWIND ?= $(BARE_HOME)/tools/frontend/node_modules/.bin/tailwindcss
TAILWIND_STAMP = $(BARE_HOME)/tools/frontend/node_modules/.package-lock.json
$(TAILWIND_STAMP): $(BARE_HOME)/tools/frontend/package-lock.json
	npm --prefix $(BARE_HOME)/tools/frontend ci --no-audit --no-fund

$(BUILD)/app.css: $(BUILD)/templates.list assets/app.css $(TEMPLATES) $(TAILWIND_STAMP) | $(BUILD)
	NODE_PATH=$(abspath $(BARE_HOME)/tools/frontend/node_modules) $(TAILWIND) -i assets/app.css -o $@ --minify

$(BUILD)/assets.gen.c: $(BUILD)/templates.list $(TEMPLATES) $(BARE_HOME)/tools/embed.py $(BUILD)/app.css $(BUILD)/htmx/.sha256
	$(PYTHON) $(BARE_HOME)/tools/embed.py $@ --templates templates --feature-templates features --css $(BUILD)/app.css --htmx $(BUILD)/htmx/htmx.js

$(BUILD)/dev.o: $(BARE_HOME)/tools/scaffolds/reload/dev.c $(BUILD)/contracts.gen.h $(BUILD)/configuration
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/%.o: %.c $(BUILD)/contracts.gen.h $(BUILD)/configuration
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(DEPFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/%.gen.o: $(BUILD)/%.gen.c $(BUILD)/configuration
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c $< -o $@

$(BARE_LIB): FORCE
	$(MAKE) -C $(BARE_HOME) BUILD=$(BARE_LIB_DIR) PROFILE=$(PROFILE) TLS=$(TLS) NETWORK=$(NETWORK) IMAGES=$(IMAGES) CC="$(CC)" CFLAGS="$(filter-out -std=c17 -Wall -Wextra -Wpedantic -Werror -pthread,$(CFLAGS))" $@

$(BUILD)/app: $(BUILD)/main.o $(OBJECTS) $(BARE_LIB) $(BUILD)/objects.list
	$(CC) $(CFLAGS) $(LDFLAGS) $(filter-out $(BUILD)/objects.list,$^) $(LDLIBS) -o $@

$(BUILD)/app-test: $(BUILD)/tests.o $(BUILD)/testkit.o $(OBJECTS) $(BARE_LIB) $(BUILD)/objects.list
	$(CC) $(CFLAGS) $(LDFLAGS) $(filter-out $(BUILD)/objects.list,$^) $(LDLIBS) -o $@

check: $(BUILD)/app
	$(PYTHON) $(BARE_HOME)/tools/contracts.py contracts.json $(BUILD) --check
	$(BUILD)/app check
	$(BUILD)/app openapi > $(BUILD)/openapi.json

test: check $(BUILD)/app-test
	$(BUILD)/app-test

clean:
	rm -rf -- $(BUILD)

-include $(OBJECTS:.o=.d) $(BUILD)/main.d $(BUILD)/tests.d $(BUILD)/testkit.d
