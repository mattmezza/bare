CC ?= cc
AR ?= ar
PYTHON ?= python3
PKG_CONFIG ?= pkg-config
PROFILE ?= native
BUILD ?= build
override BUILD := $(abspath $(BUILD))
CFLAGS ?= -O2 -g
override CPPFLAGS += -D_GNU_SOURCE -Iinclude -Isrc -I$(BUILD)/deps/sqlite -I$(BUILD)/deps/yyjson -I$(BUILD)/deps/$(EVENT_VARIANT)/source/include -I$(BUILD)/deps/$(EVENT_VARIANT)/build/include $(shell $(PKG_CONFIG) --cflags libcrypto)
# Keep bare's compiler policy out of the flags inherited by dependency probes.
override BARE_CFLAGS = $(CFLAGS) -std=c17 -Wall -Wextra -Wpedantic -Werror -pthread
CRYPTO_LIBS ?= $(shell $(PKG_CONFIG) --libs libcrypto)
ifeq ($(TLS),1)
override CPPFLAGS += -DBARE_ENABLE_TLS
EVENT_VARIANT = libevent-tls
EVENT_TLS_ARGUMENT = --tls
else
EVENT_VARIANT = libevent
endif
ifneq ($(filter 1,$(TLS) $(NETWORK)),)
TLS_LIBS ?= $(shell $(PKG_CONFIG) --libs libssl)
endif
ifeq ($(IMAGES),1)
override CPPFLAGS += -DBARE_ENABLE_IMAGES $(shell $(PKG_CONFIG) --cflags libpng libjpeg)
IMAGE_LIBS ?= $(shell $(PKG_CONFIG) --libs $(if $(filter -static,$(LDFLAGS)),--static) libpng libjpeg)
endif
override LDLIBS += $(IMAGE_LIBS) $(TLS_LIBS) $(CRYPTO_LIBS) -pthread -lm
LIB_OBJECTS = $(addprefix $(BUILD)/,http/request.o http/server.o telemetry/trace.o http/middleware.o http/rate.o http/websocket.o http/files.o http/multipart.o db/sqlite.o db/write.o db/audit.o db/jobs.o db/schedule.o db/outbox.o sqlite3.o codec/contract.o codec/validation.o codec/rollout.o yyjson.o io/drivers.o io/image.o io/mail.o io/spool.o template/render.o auth/identity.o auth/session.o auth/secrets.o)
LIB_OBJECTS += $(BUILD)/telemetry/log.o $(BUILD)/telemetry/prometheus.o
LIB_OBJECTS += $(BUILD)/io/cache.o $(BUILD)/io/buffer.o
LIB_OBJECTS += $(BUILD)/db/workers.o
LIB_OBJECTS += $(BUILD)/http/url.o $(BUILD)/http/form.o $(BUILD)/io/http_client.o
ifeq ($(NETWORK),1)
CURL_ARCHIVE = $(BUILD)/deps/curl/build/lib/libcurl.a
override CPPFLAGS += -DBARE_ENABLE_CURL -I$(BUILD)/deps/curl/source/include
LIB_OBJECTS += $(BUILD)/io/curl.o $(BUILD)/io/curl_http.o $(BUILD)/telemetry/otlp.o
endif
ifneq ($(PROFILE),api)
LIB_OBJECTS += $(BUILD)/html/render.o $(BUILD)/html/builder.o
endif

.PHONY: all cli check test clean cache-example http-client-example
all: $(BUILD)/libbare.a $(BUILD)/embedded $(BUILD)/bare
cli: $(BUILD)/bare

$(BUILD):
	mkdir -p $@

$(BUILD)/bare: tools/bare.py | $(BUILD)
	ln -sfn "$(abspath $<)" $@

$(BUILD)/%.o: src/%.c | $(BUILD)
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(BARE_CFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/deps/sqlite/.sha256: tools/dependencies.py third_party/versions.json | $(BUILD)
	$(PYTHON) tools/dependencies.py sqlite $(BUILD)/deps/sqlite

$(BUILD)/deps/yyjson/.sha256: tools/dependencies.py third_party/versions.json | $(BUILD)
	$(PYTHON) tools/dependencies.py yyjson $(BUILD)/deps/yyjson

$(BUILD)/codec/contract.o $(BUILD)/auth/identity.o $(BUILD)/db/outbox.o $(BUILD)/telemetry/otlp.o $(BUILD)/telemetry/log.o: $(BUILD)/deps/yyjson/.sha256
$(BUILD)/yyjson.o: $(BUILD)/deps/yyjson/.sha256
	$(CC) $(CPPFLAGS) $(BARE_CFLAGS) -Wno-error -c $(BUILD)/deps/yyjson/yyjson.c -o $@

$(BUILD)/db/sqlite.o: $(BUILD)/deps/sqlite/.sha256
$(BUILD)/sqlite3.o: $(BUILD)/deps/sqlite/.sha256
	$(CC) $(CPPFLAGS) $(BARE_CFLAGS) -Wno-error -DSQLITE_THREADSAFE=2 -DSQLITE_DEFAULT_MEMSTATUS=0 -DSQLITE_OMIT_LOAD_EXTENSION \
	    -DSQLITE_DQS=0 -DSQLITE_DEFAULT_WAL_SYNCHRONOUS=2 -DSQLITE_ENABLE_FTS5 -c $(BUILD)/deps/sqlite/sqlite3.c -o $@

$(BUILD)/sqlite3.o: Makefile

EVENT_ARCHIVE = $(BUILD)/deps/$(EVENT_VARIANT)/build/lib/libevent.a
$(EVENT_ARCHIVE): tools/libevent.py tools/dependencies.py third_party/versions.json $(wildcard third_party/libevent-*.patch) | $(BUILD)
	$(PYTHON) tools/libevent.py $(BUILD)/deps/$(EVENT_VARIANT) "$(CC)" $(EVENT_TLS_ARGUMENT)

WSLAY_ARCHIVE = $(BUILD)/deps/wslay/build/lib/libwslay.a
$(WSLAY_ARCHIVE): tools/wslay.py tools/dependencies.py third_party/versions.json third_party/wslay-compat.patch | $(BUILD)
	$(PYTHON) tools/wslay.py $(BUILD)/deps/wslay "$(CC)"
$(BUILD)/http/websocket.o: $(WSLAY_ARCHIVE) $(EVENT_ARCHIVE)
$(BUILD)/http/websocket.o: private override CPPFLAGS += -I$(BUILD)/deps/wslay -I$(BUILD)/deps/wslay/source/lib/includes -I$(BUILD)/deps/wslay/build/lib/includes

.PHONY: FORCE
$(BUILD)/configuration: FORCE | $(BUILD)
	@printf '%s\n' '$(PROFILE)' '$(TLS)' '$(NETWORK)' '$(IMAGES)' '$(CC)' '$(BARE_CFLAGS)' '$(CPPFLAGS)' > $@.tmp
	@cmp -s $@.tmp $@ && rm $@.tmp || mv $@.tmp $@

$(LIB_OBJECTS): $(BUILD)/configuration
$(BUILD)/http/server.o: $(EVENT_ARCHIVE)
ifeq ($(NETWORK),1)
$(CURL_ARCHIVE): tools/curl_build.py tools/dependencies.py third_party/versions.json | $(BUILD)
	$(PYTHON) tools/curl_build.py $(BUILD)/deps/curl "$(CC)"
$(BUILD)/io/curl.o: $(CURL_ARCHIVE) $(EVENT_ARCHIVE)
$(BUILD)/io/curl_http.o: $(CURL_ARCHIVE)
endif

$(BUILD)/libbare.a: $(LIB_OBJECTS) $(EVENT_ARCHIVE) $(WSLAY_ARCHIVE) $(CURL_ARCHIVE)
	rm -f $@.tmp
	$(AR) rcs $@.tmp $(LIB_OBJECTS)
	{ printf 'open %s\naddlib %s\naddlib %s\n' '$@.tmp' '$(EVENT_ARCHIVE)' '$(WSLAY_ARCHIVE)'; \
	  if test "$(TLS)" = 1; then printf 'addlib %s\n' '$(dir $(EVENT_ARCHIVE))libevent_openssl.a'; fi; \
	  if test "$(NETWORK)" = 1; then printf 'addlib %s\n' '$(CURL_ARCHIVE)'; fi; \
	  printf 'save\nend\n'; } | $(AR) -M
	mv $@.tmp $@

$(BUILD)/embedded: examples/embedded/main.c $(BUILD)/libbare.a
	$(CC) $(CPPFLAGS) $(BARE_CFLAGS) $(LDFLAGS) $^ $(LDLIBS) -o $@

$(BUILD)/cache-example: examples/cache/main.c $(BUILD)/libbare.a
	$(CC) $(CPPFLAGS) $(BARE_CFLAGS) $(LDFLAGS) $^ $(LDLIBS) -o $@

cache-example: $(BUILD)/cache-example
	$(BUILD)/cache-example

$(BUILD)/http-client-example: examples/http-client/main.c $(BUILD)/libbare.a
	$(CC) $(CPPFLAGS) $(BARE_CFLAGS) $(LDFLAGS) $^ $(LDLIBS) -o $@

http-client-example: $(BUILD)/http-client-example
	$(BUILD)/http-client-example

$(BUILD)/runtime-test: tests/runtime.c $(BUILD)/libbare.a
	$(CC) $(CPPFLAGS) $(BARE_CFLAGS) $(LDFLAGS) $^ $(LDLIBS) -o $@

$(BUILD)/contracts-test/contracts.gen.c $(BUILD)/contracts-test/contracts.gen.h &: tests/contracts/contracts.json tools/contracts.py
	$(PYTHON) tools/contracts.py $< $(BUILD)/contracts-test --display-source tests/contracts/contracts.json

$(BUILD)/contracts-test/test: tests/contracts/main.c $(BUILD)/contracts-test/contracts.gen.c $(BUILD)/libbare.a
	$(CC) $(CPPFLAGS) -I$(BUILD)/contracts-test $(BARE_CFLAGS) $(LDFLAGS) $^ $(LDLIBS) -o $@

$(BUILD)/fuzz: tests/fuzz.c $(BUILD)/libbare.a
	$(CC) $(CPPFLAGS) $(BARE_CFLAGS) $(LDFLAGS) -fsanitize=fuzzer $^ $(LDLIBS) -o $@

.PHONY: fuzz
fuzz: $(BUILD)/fuzz
	mkdir -p $(BUILD)/fuzz-corpus
	cp tests/fuzz_corpus/* $(BUILD)/fuzz-corpus/
	$(BUILD)/fuzz $(BUILD)/fuzz-corpus -runs=10000 -max_len=4096

$(BUILD)/drivers-test: tests/drivers.c $(BUILD)/libbare.a
	$(CC) $(CPPFLAGS) $(BARE_CFLAGS) $(LDFLAGS) $^ $(LDLIBS) -o $@

ifeq ($(NETWORK),1)
.PHONY: network-probe
network-probe: $(BUILD)/network-probe
$(BUILD)/network-probe: tests/network_probe.c $(BUILD)/libbare.a
	$(CC) $(CPPFLAGS) $(BARE_CFLAGS) $(LDFLAGS) $^ $(LDLIBS) -o $@
endif

check: all
test: check $(BUILD)/runtime-test $(BUILD)/drivers-test $(BUILD)/contracts-test/test cache-example http-client-example
	$(BUILD)/runtime-test
	$(BUILD)/contracts-test/test
	$(PYTHON) tests/contracts/check_generator.py
	$(PYTHON) tests/check_embed.py
	$(BUILD)/drivers-test
clean:
	rm -rf -- $(BUILD)

-include $(LIB_OBJECTS:.o=.d)
