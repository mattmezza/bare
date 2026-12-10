#include "bare.h"
#include "bare_middleware.h"
#include "bare_db.h"
#include "bare_websocket.h"
#include "bare_files.h"
#include "bare_debug.h"
#include "bare_session.h"
#include "bare_url.h"
#include "bare_trace.h"
#include "bare_metrics.h"
#include "bare_contract.h"

#include <arpa/inet.h>
#include <sqlite3.h>
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    atomic_bool entered, unblock, cancelled, host_done;
    atomic_uint closed;
    pthread_mutex_t mutex;
    pthread_t main;
    bare_host_task task;
    void *argument;
} fixture;

static void pause_ms(void)
{
    struct timespec interval = {.tv_nsec = 1000000};
    nanosleep(&interval, NULL);
}

static bare_response *ping(bare_request *request)
{
    void *allocation = bare_request_alloc(request, sizeof(max_align_t));
    assert(allocation && (uintptr_t)allocation % _Alignof(max_align_t) == 0);
    for (size_t i = 0; i < sizeof(max_align_t); ++i)
        assert(((const unsigned char *)allocation)[i] == 0);
    return bare_reply(request, 200, "text/plain", BARE_STR("pong"));
}

static bare_response *hold(bare_request *request)
{
    fixture *state = bare_request_app_context(request);
    atomic_store(&state->entered, true);
    while (!atomic_load(&state->unblock)) {
        if (bare_request_cancelled(request)) atomic_store(&state->cancelled, true);
        pause_ms();
    }
    return ping(request);
}

static bare_stream_result heartbeat(void *context, bare_stream_buffer *buffer)
{
    (void)context;
    memcpy(buffer->data, "data: alive\n\n", 13);
    buffer->len = 13;
    return BARE_STREAM_CHUNK;
}

static void stream_closed(void *context)
{
    fixture *state = context;
    atomic_fetch_add(&state->closed, 1);
}

static bare_response *stream(bare_request *request)
{
    return bare_stream(request, "text/event-stream", 20, heartbeat, stream_closed,
                       bare_request_app_context(request));
}

static bare_status dispatch_host(void *context, bare_host_task task, void *argument)
{
    fixture *state = context;
    assert(!pthread_equal(pthread_self(), state->main));
    pthread_mutex_lock(&state->mutex);
    assert(!state->task);
    state->task = task;
    state->argument = argument;
    pthread_mutex_unlock(&state->mutex);
    return BARE_OK;
}

static void run_on_main(void *context)
{
    fixture *state = context;
    assert(pthread_equal(pthread_self(), state->main));
    atomic_store(&state->host_done, true);
}

static bare_response *host(bare_request *request)
{
    return bare_request_dispatch_host(request, run_on_main, bare_request_app_context(request))
        == BARE_OK ? ping(request) : bare_error(request, BARE_INTERNAL);
}

static int open_connection(const char *address)
{
    const char *port = strchr(address, ':') + 1;
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    assert(fd >= 0);
    struct timeval timeout = {.tv_sec = 3};
    assert(!setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)));
    struct sockaddr_in remote = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
                                 .sin_port = htons((uint16_t)atoi(port))};
    assert(!connect(fd, (struct sockaddr *)&remote, sizeof(remote)));
    return fd;
}

static int send_request(const char *address, const char *method, const char *target,
                        const char *extra)
{
    int fd = open_connection(address);
    char message[1024];
    int len = snprintf(message, sizeof(message), "%s %s HTTP/1.1\r\nHost: %s\r\n%s",
                       method, target, address, extra);
    assert(write(fd, message, (size_t)len) == len);
    return fd;
}

static void expect(int fd, const char *needle, bool close_fd)
{
    char response[4096] = {0};
    size_t read_bytes = 0;
    while (!strstr(response, needle) && read_bytes < sizeof(response) - 1) {
        ssize_t n = read(fd, response + read_bytes, sizeof(response) - 1 - read_bytes);
        if (n <= 0) break;
        read_bytes += (size_t)n;
    }
    if (!strstr(response, needle)) fprintf(stderr, "Expected %s in %s\n", needle, response);
    assert(strstr(response, needle));
    if (close_fd) close(fd);
}

static void wait_flag(atomic_bool *flag)
{
    for (unsigned i = 0; i < 3000 && !atomic_load(flag); ++i) pause_ms();
    assert(atomic_load(flag));
}

typedef struct {
    atomic_bool entered;
    atomic_bool release;
} blocking_trace_sink;

static bare_status export_trace(void *context, const bare_span_record *records, size_t count)
{
    blocking_trace_sink *sink = context;
    assert(count == 1 && !strcmp(records[0].name, "bounded export"));
    atomic_store(&sink->entered, true);
    wait_flag(&sink->release);
    return BARE_OK;
}

static void trace_backpressure(void)
{
    blocking_trace_sink sink = {0};
    bare_tracer *tracer;
    assert(bare_tracer_open(&(bare_tracer_options){.export = export_trace, .context = &sink,
        .sample_basis_points = 10000, .capacity = 1}, &tracer) == BARE_OK);
    bare_span span;
    assert(bare_span_begin(tracer, "bounded export", BARE_SPAN_INTERNAL, (bare_trace_context){0}, &span));
    bare_span_end(tracer, &span, false);
    wait_flag(&sink.entered);
    for (unsigned i = 0; i < 2; ++i) {
        assert(bare_span_begin(tracer, "bounded export", BARE_SPAN_INTERNAL, (bare_trace_context){0}, &span));
        bare_span_end(tracer, &span, false);
    }
    assert(bare_tracer_flush(tracer, 1) == BARE_DEADLINE);
    assert(bare_tracer_metrics(tracer).dropped == 1);
    atomic_store(&sink.release, true);
    assert(bare_tracer_flush(tracer, 3000) == BARE_OK);
    assert(bare_tracer_metrics(tracer).exported == 2);
    bare_tracer_close(tracer);
}

typedef struct { atomic_bool entered, release; atomic_uint written; pthread_t producer; } blocking_log_sink;

static bare_status capture_log(void *context, const bare_log_record *record)
{
    blocking_log_sink *sink = context;
    assert(!pthread_equal(pthread_self(), sink->producer));
    atomic_store(&sink->entered, true);
    wait_flag(&sink->release);
    assert(!strcmp(record->service_name, "logger-test") && !strcmp(record->event.name, "test.record"));
    assert(record->unix_ns > 0 && record->event.request_id == 42 && record->event.field_count == 1);
    const bare_log_field *field = record->event.fields;
    assert(field->type == BARE_LOG_STRING && !strcmp(field->name, "detail"));
    assert(field->value.text.len == 5 && !memcmp(field->value.text.data, "value", 5));
    atomic_fetch_add(&sink->written, 1);
    return BARE_OK;
}

static void logger_backpressure(void)
{
    blocking_log_sink sink = {.producer = pthread_self()};
    bare_logger *logger;
    assert(bare_logger_open(&(bare_logger_options){.service_name = "logger-test", .capacity = 1,
        .sink = capture_log, .context = &sink}, &logger) == BARE_OK);
    char bytes[] = "value";
    bare_log_field field = bare_log_text("detail", (bare_str){bytes, 5});
    bare_log_event event = {.name = "test.record", .level = BARE_LOG_INFO,
        .fields = &field, .field_count = 1, .request_id = 42};
    assert(bare_log_write(logger, &event) == BARE_OK);
    wait_flag(&sink.entered);
    uint64_t drops = bare_logger_metrics(logger).dropped;
    field.name = "trace_id";
    assert(bare_log_write(logger, &event) == BARE_INVALID);
    field.name = "detail";
    assert(bare_log_write(logger, &event) == BARE_OK);
    assert(bare_log_write(logger, &event) == BARE_BUSY);
    memset(bytes, 'x', sizeof(bytes));
    assert(bare_logger_close(logger, 1) == BARE_DEADLINE);
    assert(bare_logger_metrics(logger).dropped == drops + 1);
    atomic_store(&sink.release, true);
    assert(bare_logger_close(logger, 3000) == BARE_OK);
    assert(atomic_load(&sink.written) == 2);
}

static bare_response *observe(bare_request *request) { return bare_prometheus(request, NULL); }

static void metrics_queue_wait(void)
{
    fixture state = {0};
    const bare_route routes[] = {
        {.method = BARE_GET, .path = "/hold", .access = BARE_PUBLIC, .handler = hold},
        {.method = BARE_GET, .path = "/ping", .access = BARE_PUBLIC, .handler = ping},
        {.method = BARE_GET, .path = "/metrics", .access = BARE_PUBLIC, .handler = observe},
    };
    bare_app app = {.routes = routes, .route_count = sizeof(routes) / sizeof(*routes), .context = &state};
    bare_server *server;
    assert(bare_server_start(&app, &(bare_server_options){.workers = 1, .measure_requests = true}, &server) == BARE_OK);
    const char *address = bare_server_address(server);
    int active = send_request(address, "GET", "/hold", "\r\n");
    wait_flag(&state.entered);
    int queued = send_request(address, "GET", "/ping", "\r\n");
    for (unsigned i = 0; i < 1000 && !bare_server_metrics(server).queued; ++i) pause_ms();
    assert(bare_server_metrics(server).queued == 1);
    for (unsigned i = 0; i < 50; ++i) pause_ms();
    atomic_store(&state.unblock, true);
    expect(active, "pong", true);
    expect(queued, "pong", true);
    for (unsigned i = 0; i < 1000 && bare_server_metrics(server).completed < 2; ++i) pause_ms();
    FILE *reply = fdopen(send_request(address, "GET", "/metrics", "\r\n"), "r");
    assert(reply);
    double sum = 0;
    unsigned count = 0;
    char line[256];
    while (fgets(line, sizeof(line), reply)) {
        if (sscanf(line, "bare_http_duration_seconds_sum{stage=\"queue\"} %lf", &sum) == 1) continue;
        if (sscanf(line, "bare_http_duration_seconds_count{stage=\"queue\"} %u", &count) == 1) break;
    }
    fclose(reply);
    assert(count == 2 && sum >= 0.045);
    assert(bare_server_stop(server, 2000) == BARE_OK);
    assert(bare_server_destroy(server) == BARE_OK);
}

static void ws_echo(bare_ws *ws, void *context, bare_ws_message_type type, bare_str message)
{
    (void)context;
    assert(bare_ws_send(ws, type, message) == BARE_OK);
}

static void ws_closed(void *context, uint16_t code)
{
    atomic_store((atomic_uint *)context, code);
}

static bare_response *websocket(bare_request *request)
{
    const bare_websocket_options options = {.subprotocol = "bare.echo", .message_bytes = 64,
        .context = bare_request_app_context(request), .message = ws_echo, .close = ws_closed};
    return bare_websocket(request, &options);
}

static int request_ws(const char *address, const char *origin)
{
    char headers[384];
    snprintf(headers, sizeof(headers), "Connection: Upgrade\r\nUpgrade: websocket\r\n"
        "Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
        "Sec-WebSocket-Protocol: bare.echo\r\nOrigin: http://%s\r\n\r\n", origin);
    return send_request(address, "GET", "/ws", headers);
}

static void read_frame(int fd, const unsigned char *expected, size_t size)
{
    unsigned char bytes[128];
    assert(size < sizeof(bytes));
    size_t offset = 0;
    while (offset < size) {
        ssize_t count = read(fd, bytes + offset, size - offset);
        assert(count > 0);
        offset += (size_t)count;
    }
    assert(!memcmp(bytes, expected, size));
}

static void websocket_transport(void)
{
    atomic_uint closed = 0;
    const bare_route routes[] = {
        {.method = BARE_GET, .path = "/ws", .access = BARE_PUBLIC, .handler = websocket},
        {.method = BARE_GET, .path = "/ping", .access = BARE_PUBLIC, .handler = ping},
    };
    const bare_app app = {.routes = routes, .route_count = 2, .context = &closed};
    const bare_server_options options = {.max_websockets = 1, .workers = 1};
    bare_server *server;
    assert(bare_server_start(&app, &options, &server) == BARE_OK);
    const char *address = bare_server_address(server);
    expect(request_ws(address, "bad.example.test"), " 403 ", true);
    int socket = request_ws(address, address);
    expect(socket, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=", false);
    expect(request_ws(address, address), " 503 ", true);
    expect(send_request(address, "GET", "/ping", "\r\n"), "pong", true);
    const unsigned char text[] = {0x81, 0x82, 1, 2, 3, 4, 'h' ^ 1, 'i' ^ 2};
    assert(write(socket, text, sizeof(text)) == sizeof(text));
    read_frame(socket, (unsigned char[]){0x81, 2, 'h', 'i'}, 4);
    const unsigned char fragmented[] = {0x02, 0x81, 1, 2, 3, 4, 0 ^ 1,
        0x80, 0x81, 1, 2, 3, 4, 255 ^ 1};
    assert(write(socket, fragmented, sizeof(fragmented)) == sizeof(fragmented));
    read_frame(socket, (unsigned char[]){0x82, 2, 0, 255}, 4);
    const unsigned char ping_frame[] = {0x89, 0x81, 1, 2, 3, 4, 'p' ^ 1};
    assert(write(socket, ping_frame, sizeof(ping_frame)) == sizeof(ping_frame));
    read_frame(socket, (unsigned char[]){0x8a, 1, 'p'}, 3);
    const unsigned char close_frame[] = {0x88, 0x82, 1, 2, 3, 4, 3 ^ 1, 245 ^ 2};
    assert(write(socket, close_frame, sizeof(close_frame)) == sizeof(close_frame));
    read_frame(socket, (unsigned char[]){0x88, 2, 3, 245}, 4);
    close(socket);
    for (unsigned i = 0; i < 3000 && !atomic_load(&closed); ++i) pause_ms();
    assert(atomic_load(&closed) == 1013);
    assert(bare_server_stop(server, 2000) == BARE_OK);
    assert(bare_server_destroy(server) == BARE_OK);
}

static atomic_bool topics_stall, topics_stalled, topics_limits;

static bool same_str(bare_str value, bare_str expected)
{
    return value.len == expected.len && !memcmp(value.data, expected.data, value.len);
}

static void topic_open(bare_ws *ws, void *context)
{
    bare_str *topic = context;
    if (!same_str(*topic, BARE_STR("limits"))) {
        assert(bare_ws_subscribe(ws, *topic) == BARE_OK);
        return;
    }
    char wide[BARE_WS_TOPIC_BYTES + 1];
    memset(wide, 'w', sizeof(wide));
    assert(bare_ws_subscribe(ws, BARE_STR("")) == BARE_INVALID);
    assert(bare_ws_subscribe(ws, (bare_str){wide, sizeof(wide)}) == BARE_INVALID);
    assert(bare_ws_subscribe(ws, (bare_str){wide, BARE_WS_TOPIC_BYTES}) == BARE_OK);
    char name[] = "limit:0";
    for (char i = '1'; i < '1' + BARE_WS_SUBSCRIPTIONS - 1; ++i) {
        name[6] = i;
        assert(bare_ws_subscribe(ws, BARE_STR(name)) == BARE_OK);
    }
    assert(bare_ws_subscribe(ws, BARE_STR("limit:1")) == BARE_OK);
    assert(bare_ws_subscribe(ws, BARE_STR("limits")) == BARE_BUSY);
    assert(bare_ws_unsubscribe(ws, BARE_STR("limit:1")) == BARE_OK);
    assert(bare_ws_unsubscribe(ws, BARE_STR("never")) == BARE_OK);
    assert(bare_ws_subscribe(ws, BARE_STR("limits")) == BARE_OK);
    atomic_store(&topics_limits, true);
}

static void topic_message(bare_ws *ws, void *context, bare_ws_message_type type, bare_str message)
{
    (void)type;
    assert(same_str(message, BARE_STR("u")));
    assert(bare_ws_unsubscribe(ws, *(bare_str *)context) == BARE_OK);
    assert(bare_ws_subscribe(ws, BARE_STR("after")) == BARE_OK);
    assert(bare_ws_send(ws, BARE_WS_TEXT, BARE_STR("ok")) == BARE_OK);
}

static void topic_tick(bare_ws *ws, void *context)
{
    (void)ws;
    (void)context;
    while (atomic_load(&topics_stall)) {
        atomic_store(&topics_stalled, true);
        pause_ms();
    }
}

static bare_response *topic_socket(bare_request *request)
{
    bare_str *topic = bare_request_alloc(request, sizeof(*topic));
    if (!topic) return NULL;
    *topic = bare_request_query(request);
    return bare_websocket(request, &(bare_websocket_options){.context = topic, .open = topic_open,
        .message = topic_message, .tick = topic_tick});
}

static bare_response *announce(bare_request *request)
{
    assert(bare_request_publish(request, BARE_STR(""), BARE_WS_TEXT, BARE_STR("x")) == BARE_INVALID);
    bare_status status = bare_request_publish(request, BARE_STR("workspace:7"), BARE_WS_TEXT, BARE_STR("handler"));
    return status == BARE_OK ? bare_reply(request, 200, "text/plain", BARE_STR("published")) : bare_error(request, status);
}

static int open_topic(const char *address, const char *target)
{
    char headers[256], response[1024];
    snprintf(headers, sizeof(headers), "Connection: Upgrade\r\nUpgrade: websocket\r\nSec-WebSocket-Version: 13\r\n"
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nOrigin: http://%s\r\n\r\n", address);
    int fd = send_request(address, "GET", target, headers);
    size_t length = 0;
    while (length < 4 || memcmp(response + length - 4, "\r\n\r\n", 4)) {
        assert(length < sizeof(response) - 1 && read(fd, response + length, 1) == 1);
        ++length;
    }
    response[length] = '\0';
    assert(strstr(response, " 101 "));
    return fd;
}

static void read_text(int fd, const char *text)
{
    unsigned char frame[128] = {0x81, (unsigned char)strlen(text)};
    memcpy(frame + 2, text, strlen(text));
    read_frame(fd, frame, strlen(text) + 2);
}

typedef struct {
    bare_server *server;
    const char *topic, *payload;
    atomic_bool cancelled;
} publisher;

static void *publish_once(void *argument)
{
    publisher *job = argument;
    assert(bare_server_publish(job->server, (bare_str){job->topic, strlen(job->topic)}, BARE_WS_TEXT,
                               (bare_str){job->payload, strlen(job->payload)}) == BARE_OK);
    return NULL;
}

static void *publish_until_stop(void *argument)
{
    publisher *job = argument;
    for (;;) {
        bare_status status = bare_server_publish(job->server, BARE_STR("race"), BARE_WS_TEXT, BARE_STR("tick"));
        if (status == BARE_CANCELLED) break;
        assert(status == BARE_OK || status == BARE_BUSY);
    }
    atomic_store(&job->cancelled, true);
    return NULL;
}

static void publish_from(bare_server *server, const char *topic, const char *payload)
{
    publisher job = {.server = server, .topic = topic, .payload = payload};
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, publish_once, &job));
    assert(!pthread_join(thread, NULL));
}

static void stall_reactor(bool on)
{
    atomic_store(&topics_stalled, false);
    atomic_store(&topics_stall, on);
    if (on) wait_flag(&topics_stalled);
}

static void websocket_topics(void)
{
    const bare_route routes[] = {
        {.method = BARE_GET, .path = "/topic", .access = BARE_PUBLIC, .handler = topic_socket},
        {.method = BARE_GET, .path = "/announce", .access = BARE_PUBLIC, .handler = announce},
    };
    const bare_app app = {.routes = routes, .route_count = 2};
    bare_test_response response;
    assert(bare_test_request(&app, &(bare_test_input){.method = BARE_GET, .target = "/announce"}, &response) == BARE_OK);
    assert(response.code == 200);
    bare_test_response_destroy(&response);

    bare_server *server;
    assert(bare_server_start(&app, &(bare_server_options){.publish_queue = 4097}, &server) == BARE_INVALID);
    const bare_server_options options = {.workers = 2, .max_websockets = 8, .publish_queue = 4, .publish_bytes = 256};
    assert(bare_server_start(&app, &options, &server) == BARE_OK);
    const char *address = bare_server_address(server);
    int first = open_topic(address, "/topic?workspace:7"), second = open_topic(address, "/topic?workspace:7");
    int user = open_topic(address, "/topic?user:42"), other = open_topic(address, "/topic?workspace:8");
    int limits = open_topic(address, "/topic?limits");
    wait_flag(&topics_limits);

    publish_from(server, "workspace:7", "hello");
    publish_from(server, "user:42", "only you");
    publish_from(server, "workspace:8", "eight");
    read_text(first, "hello");
    read_text(second, "hello");
    read_text(user, "only you");
    read_text(other, "eight");

    const unsigned char unsubscribe[] = {0x81, 0x81, 0, 0, 0, 0, 'u'};
    assert(write(first, unsubscribe, sizeof(unsubscribe)) == sizeof(unsubscribe));
    read_text(first, "ok");
    publish_from(server, "workspace:7", "again");
    publish_from(server, "after", "later");
    read_text(second, "again");
    read_text(first, "later");
    publish_from(server, "limits", "cap");
    read_text(limits, "cap");
    expect(send_request(address, "GET", "/announce", "\r\n"), "published", true);
    read_text(second, "handler");

    char large[200];
    memset(large, 'l', sizeof(large));
    assert(bare_server_publish(server, BARE_STR(""), BARE_WS_TEXT, BARE_STR("x")) == BARE_INVALID);
    assert(bare_server_publish(server, BARE_STR("t"), BARE_WS_BINARY + 1, BARE_STR("x")) == BARE_INVALID);
    assert(bare_server_publish(server, BARE_STR("t"), BARE_WS_TEXT, (bare_str){large, 65537}) == BARE_TOO_LARGE);
    stall_reactor(true);
    assert(bare_server_publish(server, BARE_STR("nobody"), BARE_WS_BINARY, (bare_str){large, 200}) == BARE_OK);
    assert(bare_server_publish(server, BARE_STR("nobody"), BARE_WS_BINARY, (bare_str){large, 100}) == BARE_BUSY);
    for (int i = 0; i < 3; ++i)
        assert(bare_server_publish(server, BARE_STR("nobody"), BARE_WS_TEXT, BARE_STR("x")) == BARE_OK);
    assert(bare_server_publish(server, BARE_STR("nobody"), BARE_WS_TEXT, BARE_STR("x")) == BARE_BUSY);
    stall_reactor(false);
    bare_metrics metrics = bare_server_metrics(server);
    assert(metrics.published == 11 && metrics.publish_rejects == 2);
    for (unsigned i = 0; i < 1000 && bare_server_publish(server, BARE_STR("user:42"), BARE_WS_TEXT,
                                                         BARE_STR("drained")) == BARE_BUSY; ++i) pause_ms();
    read_text(user, "drained");
    assert(bare_server_stop(server, 2000) == BARE_OK);
    assert(bare_server_publish(server, BARE_STR("user:42"), BARE_WS_TEXT, BARE_STR("late")) == BARE_CANCELLED);
    assert(bare_server_destroy(server) == BARE_OK);
    close(first);
    close(second);
    close(user);
    close(other);
    close(limits);

    /* One drain bursting past a socket's outbound limit closes it like a slow consumer. */
    assert(bare_server_start(&app, &(bare_server_options){.workers = 2}, &server) == BARE_OK);
    address = bare_server_address(server);
    int burst = open_topic(address, "/topic?burst");
    char *payload = malloc(40000);
    assert(payload);
    memset(payload, 'b', 40000);
    stall_reactor(true);
    assert(bare_server_publish(server, BARE_STR("burst"), BARE_WS_TEXT, (bare_str){payload, 40000}) == BARE_OK);
    assert(bare_server_publish(server, BARE_STR("burst"), BARE_WS_TEXT, (bare_str){payload, 40000}) == BARE_OK);
    stall_reactor(false);
    read_frame(burst, (unsigned char[]){0x81, 126, 40000 >> 8, 40000 & 255}, 4);
    for (size_t left = 40000; left;) {
        ssize_t count = read(burst, payload, left);
        assert(count > 0);
        left -= (size_t)count;
    }
    read_frame(burst, (unsigned char[]){0x88, 2, 1013 >> 8, 1013 & 255}, 4);
    free(payload);
    close(burst);

    /* Publishers racing stop see BARE_CANCELLED and leave nothing behind. */
    int racer = open_topic(address, "/topic?race");
    publisher jobs[8];
    pthread_t threads[8];
    for (size_t i = 0; i < 8; ++i) {
        jobs[i] = (publisher){.server = server};
        assert(!pthread_create(&threads[i], NULL, publish_until_stop, &jobs[i]));
    }
    read_text(racer, "tick");
    assert(bare_server_stop(server, 2000) == BARE_OK);
    for (size_t i = 0; i < 8; ++i) {
        assert(!pthread_join(threads[i], NULL));
        assert(atomic_load(&jobs[i].cancelled));
    }
    assert(bare_server_metrics(server).published > 0);
    assert(bare_server_destroy(server) == BARE_OK);
    close(racer);
}

static bare_response *upload_file(bare_request *request)
{
    char bytes[193];
    size_t total = 0;
    size_t length = bare_upload_size(request);
    while (total < length) {
        size_t count;
        bare_status status = bare_upload_read(request, total, bytes, sizeof(bytes), &count);
        if (status != BARE_OK) return bare_error(request, status);
        assert(count && count <= length - total);
        for (size_t i = 0; i < count; ++i) assert(bytes[i] == (char)('a' + (i + total) % 26));
        total += count;
    }
    return bare_reply(request, 200, "text/plain", BARE_STR("upload verified"));
}

static bare_response *download_file(bare_request *request)
{
    int fd = open(bare_request_app_context(request), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    const bare_file_options options = {.attachment = "a file.txt", .etag = "\"fixture\""};
    return bare_file_reply(request, fd, &options);
}

static void file_transport(void)
{
    char directory[] = "build/bare-files-XXXXXX";
    assert(mkdtemp(directory));
    char filename[128];
    snprintf(filename, sizeof(filename), "%s/file", directory);
    int file = open(filename, O_CREAT | O_EXCL | O_WRONLY, 0600);
    assert(file >= 0 && write(file, "abcdefghijklmnopqrstuvwxyz", 26) == 26);
    close(file);
    const bare_route routes[] = {
        {.method = BARE_GET, .path = "/file", .access = BARE_PUBLIC, .handler = download_file},
        {.method = BARE_PUT, .path = "/file", .access = BARE_PUBLIC, .handler = upload_file, .spool_body = true},
    };
    const bare_app app = {.routes = routes, .route_count = 2, .context = filename};
    const bare_server_options options = {.upload_directory = directory, .upload_bytes = 280000};
    bare_server *server;
    assert(!chmod(directory, 0755));
    assert(bare_server_start(&app, &options, &server) == BARE_IO);
    assert(!chmod(directory, 0700));
    assert(bare_server_start(&app, &options, &server) == BARE_OK);
    const char *address = bare_server_address(server);
    char headers[220];
    snprintf(headers, sizeof(headers), "Origin: http://%s\r\nContent-Length: 280001\r\n\r\n", address);
    expect(send_request(address, "PUT", "/file", headers), " 413 ", true);
    snprintf(headers, sizeof(headers), "Origin: http://%s\r\nContent-Length: 96000\r\n\r\n", address);
    int fd = send_request(address, "PUT", "/file", headers);
    char bytes[4000];
    for (unsigned block = 0; block < 24; ++block) {
        for (size_t i = 0; i < sizeof(bytes); ++i) bytes[i] = (char)('a' + (block * sizeof(bytes) + i) % 26);
        assert(write(fd, bytes, sizeof(bytes)) == (ssize_t)sizeof(bytes));
    }
    expect(fd, "upload verified", true);
    expect(send_request(address, "GET", "/file", "\r\n"), "abcdefghijklmnopqrstuvwxyz", true);
    expect(send_request(address, "HEAD", "/file", "\r\n"), "Content-Length: 26", true);
    expect(send_request(address, "GET", "/file", "Range: bytes=24-25\r\n\r\n"), "Content-Range: bytes 24-25/26", true);
    expect(send_request(address, "GET", "/file", "Range: bytes=99-\r\n\r\n"), " 416 ", true);
    expect(send_request(address, "GET", "/file", "If-None-Match: \"fixture\"\r\n\r\n"), " 304 ", true);
    assert(bare_server_stop(server, 2000) == BARE_OK && bare_server_destroy(server) == BARE_OK);
    assert(!unlink(filename) && !rmdir(directory));
}

static bool socket_policy(bare_request *, char *, size_t, void *);
static bare_response *framed_page(bare_request *);
static bare_status csrf_guard(bare_request *, bare_access);
static atomic_uint blob_fetches;

static bare_status alphabet_get_range(void *context, const bare_request *request, bare_str key,
                                      size_t offset, size_t length, bare_blob_sink sink, void *output)
{
    (void)request;
    (void)key;
    atomic_fetch_add(&blob_fetches, 1);
    if (!length) length = strlen(context);
    return offset + length > strlen(context) ? BARE_BAD_INPUT :
        sink(output, (bare_str){(const char *)context + offset, length});
}

static bare_status alphabet_get(void *context, const bare_request *request, bare_str key,
                                bare_blob_sink sink, void *output)
{
    return alphabet_get_range(context, request, key, 0, 0, sink, output);
}

static bare_response *reply_with_blob(bare_request *request, bool revalidate)
{
    const bare_blob_driver *driver = bare_request_app_context(request);
    bare_str size = bare_request_param(request, "size");
    const bare_blob_reply_options options = {.size = strtoul(size.data, NULL, 10), .etag = "\"v1\"",
        .content_type = "text/plain", .max_window = 4, .private_revalidate = revalidate};
    return bare_blob_reply(request, driver, BARE_STR("letters"), &options);
}

static bare_response *download_blob(bare_request *request)
{
    return reply_with_blob(request, false);
}

static bare_response *download_private_blob(bare_request *request)
{
    bare_response *response = reply_with_blob(request, true);
    assert(bare_response_header(response, "Cache-Control", "public, max-age=3600") == BARE_INVALID);
    return response;
}

static void reply_contains(const char *address, const char *method, const char *target,
                           const char *headers, const char *first, const char *second)
{
    char extra[256], reply[2048] = {0};
    snprintf(extra, sizeof(extra), "Connection: close\r\n%s\r\n", headers);
    int fd = send_request(address, method, target, extra);
    size_t used = 0;
    for (ssize_t n; used < sizeof(reply) - 1 && (n = read(fd, reply + used, sizeof(reply) - 1 - used)) > 0;)
        used += (size_t)n;
    close(fd);
    if (!strstr(reply, first) || (second && !strstr(reply, second)))
        fprintf(stderr, "Expected %s and %s in %s\n", first, second ? second : "", reply);
    assert(strstr(reply, first) && (!second || strstr(reply, second)));
}

static void blob_transport(void)
{
    char directory[] = "build/bare-blobs-XXXXXX";
    assert(mkdtemp(directory));
    char letters[] = "abcdefghijklmnopqrstuvwxyz";
    bare_blob_driver remote = {.context = letters, .get = alphabet_get, .get_range = alphabet_get_range,
        .max_bytes = 64};
    const bare_route routes[] = {
        {.method = BARE_GET, .path = "/blob/{size}", .access = BARE_PUBLIC, .handler = download_blob},
        {.method = BARE_GET, .path = "/private/{size}", .access = BARE_SESSION, .handler = download_private_blob},
    };
    const bare_app app = {.routes = routes, .route_count = 2, .authorize = csrf_guard, .context = &remote};
    bare_server *server;
    assert(bare_server_start(&app, &(bare_server_options){.upload_directory = directory}, &server) == BARE_OK);
    const char *address = bare_server_address(server);
    reply_contains(address, "GET", "/blob/26", "", " 200 ", "\r\n\r\nabcdefghijklmnopqrstuvwxyz");
    reply_contains(address, "GET", "/blob/26", "Range: bytes=2-\r\n", "Content-Range: bytes 2-5/26",
                   "Content-Length: 4\r\n");
    reply_contains(address, "GET", "/blob/26", "Range: bytes=2-\r\n", " 206 ", "\r\n\r\ncdef");
    reply_contains(address, "GET", "/blob/26", "Range: bytes=-3\r\n", "Content-Range: bytes 23-25/26", "xyz");
    reply_contains(address, "GET", "/blob/26", "Range: bytes=10-\r\nIf-Range: \"v0\"\r\n", " 200 ",
                   "Content-Length: 26\r\n");
    reply_contains(address, "GET", "/blob/25", "", " 500 ", NULL);
    assert(atomic_load(&blob_fetches) == 6);
    reply_contains(address, "GET", "/blob/26", "Range: bytes=26-\r\n", " 416 ", "Content-Range: bytes */26");
    reply_contains(address, "GET", "/blob/26", "If-None-Match: \"v1\"\r\n", " 304 ", "Cache-Control: private, no-store");
    reply_contains(address, "HEAD", "/blob/26", "", " 200 ", "Content-Length: 26\r\n");
    reply_contains(address, "HEAD", "/blob/26", "Range: bytes=0-\r\n", " 206 ", "Content-Length: 4\r\n");
    reply_contains(address, "GET", "/private/26", "If-None-Match: \"v1\"\r\n", " 401 ", "Cache-Control: private, no-store");
    reply_contains(address, "GET", "/private/26", "Cookie: session=valid\r\nIf-None-Match: \"old\", W/\"v1\"\r\n",
                   " 304 ", "Cache-Control: private, no-cache");
    reply_contains(address, "HEAD", "/private/26", "Cookie: session=valid\r\n", " 200 ", "Vary: Cookie, Authorization");
    assert(atomic_load(&blob_fetches) == 6);
    reply_contains(address, "GET", "/private/26", "Cookie: session=valid\r\nIf-None-Match: \"old\"\r\n",
                   "Cache-Control: private, no-cache", "\r\n\r\nabcdefghijklmnopqrstuvwxyz");
    assert(atomic_load(&blob_fetches) == 7);
    remote.get_range = NULL;
    reply_contains(address, "GET", "/blob/26", "Range: bytes=2-\r\n", " 200 ", "Content-Length: 26\r\n");
    assert(bare_server_stop(server, 2000) == BARE_OK && bare_server_destroy(server) == BARE_OK);

    char filename[128];
    snprintf(filename, sizeof(filename), "%s/letters", directory);
    int file = open(filename, O_CREAT | O_EXCL | O_WRONLY, 0600);
    assert(file >= 0 && write(file, letters, 26) == 26);
    close(file);
    bare_local_blobs *local;
    assert(bare_local_blobs_open(directory, 64, &local) == BARE_OK);
    bare_blob_driver blobs = bare_local_blobs_interface(local);
    const bare_app local_app = {.routes = routes, .route_count = 2, .authorize = csrf_guard, .context = &blobs};
    assert(bare_server_start(&local_app, &(bare_server_options){.file_io = true}, &server) == BARE_OK);
    address = bare_server_address(server);
    reply_contains(address, "GET", "/blob/0", "Range: bytes=24-\r\n", "Content-Range: bytes 24-25/26", "yz");
    reply_contains(address, "GET", "/private/0", "Cookie: session=valid\r\nIf-None-Match: \"v1\"\r\n",
                   " 304 ", "Cache-Control: private, no-cache");
    assert(bare_server_stop(server, 2000) == BARE_OK && bare_server_destroy(server) == BARE_OK);
    bare_local_blobs_close(local);
    assert(!unlink(filename) && !rmdir(directory));
}

static void middleware(void)
{
    bare_rate_limiter *limit;
    assert(bare_rate_open(&(bare_rate_options){.requests = 2, .window_ms = 5000, .capacity = 4},
                         &limit) == BARE_OK);
    const bare_layer layers[] = {bare_security_headers(NULL), bare_rate_limit(limit)};
    const bare_route route = {.method = BARE_GET, .path = "/ping", .access = BARE_PUBLIC,
                              .handler = ping};
    const bare_app app = {.routes = &route, .route_count = 1, .layers = layers, .layer_count = 2};
    bare_test_input input = {.method = BARE_HEAD, .target = "/ping"};
    bare_test_response response;
    assert(bare_test_request(&app, &input, &response) == BARE_OK);
    assert(response.code == 200 && response.body.len == 0);
    assert(!strcmp(bare_test_header(&response, "X-Frame-Options").data, "DENY"));
    bare_test_response_destroy(&response);
    input.method = BARE_PUT;
    assert(bare_test_request(&app, &input, &response) == BARE_OK);
    assert(response.code == 405 && !strcmp(bare_test_header(&response, "Allow").data, "GET, HEAD, OPTIONS"));
    bare_test_response_destroy(&response);
    assert(bare_test_request(&app, &input, &response) == BARE_OK);
    assert(response.code == 429 && bare_test_header(&response, "Retry-After").data);
    bare_test_response_destroy(&response);
    bare_rate_close(limit);

    const bare_cors_options cors = {.origin = "https://client.example.test",
        .methods = BARE_METHOD_BIT(BARE_GET), .allow_headers = "Authorization, X-Trace"};
    const bare_layer cors_layer = bare_cors(&cors);
    bare_app cross = app;
    cross.layers = &cors_layer;
    cross.layer_count = 1;
    const bare_header headers[] = {{"Origin", cors.origin}, {"Access-Control-Request-Method", "GET"},
        {"Access-Control-Request-Headers", "authorization, x-trace"}};
    input = (bare_test_input){.method = BARE_OPTIONS, .target = "/ping", .headers = headers, .header_count = 3};
    assert(bare_test_request(&cross, &input, &response) == BARE_OK);
    assert(response.code == 204 && !strcmp(bare_test_header(&response, "Access-Control-Allow-Origin").data, cors.origin));
    bare_test_response_destroy(&response);
    input.target = "/missing";
    assert(bare_test_request(&cross, &input, &response) == BARE_OK);
    assert(response.code == 403 && !bare_test_header(&response, "Access-Control-Allow-Origin").data);
    bare_test_response_destroy(&response);

    const bare_route framed[] = {route, {.method = BARE_GET, .path = "/framed", .access = BARE_PUBLIC, .handler = framed_page}};
    const bare_security_options policy = {.content_security_policy = "default-src 'none'",
        .permissions_policy = "camera=(self)", .content_security_policy_for = socket_policy};
    const bare_layer security = bare_security_headers(&policy);
    const bare_app secured = {.routes = framed, .route_count = 2, .layers = &security, .layer_count = 1};
    const bare_header host = {"Host", "chat.example.test"};
    input = (bare_test_input){.method = BARE_GET, .target = "/ping", .headers = &host, .header_count = 1};
    assert(bare_test_request(&secured, &input, &response) == BARE_OK);
    assert(!strcmp(bare_test_header(&response, "Content-Security-Policy").data,
                   "default-src 'self'; connect-src 'self' wss://chat.example.test"));
    assert(!strcmp(bare_test_header(&response, "Permissions-Policy").data, "camera=(self)"));
    bare_test_response_destroy(&response);
    input = (bare_test_input){.method = BARE_GET, .target = "/framed"};
    assert(bare_test_request(&secured, &input, &response) == BARE_OK);
    assert(!strcmp(bare_test_header(&response, "Content-Security-Policy").data, "default-src 'none'"));
    assert(!strcmp(bare_test_header(&response, "X-Frame-Options").data, "SAMEORIGIN"));
    bare_test_response_destroy(&response);
}

static bool socket_policy(bare_request *request, char *buffer, size_t capacity, void *context)
{
    (void)context;
    bare_str host = bare_request_header(request, "Host");
    if (!host.data) return false;
    int size = snprintf(buffer, capacity, "default-src 'self'; connect-src 'self' wss://%.*s", (int)host.len, host.data);
    return size > 0 && (size_t)size < capacity;
}

static bare_response *framed_page(bare_request *request)
{
    bare_response *response = ping(request);
    assert(bare_response_header(response, "X-Frame-Options", "SAMEORIGIN") == BARE_OK);
    return response;
}

static const bare_asset fixture_asset = {.content_type = "text/css; charset=utf-8",
    .data = {"body{}", 6}, .gzip = {"zipped", 6}, .etag = "\"abc\""};

static bare_response *asset_page(bare_request *request)
{
    return bare_asset_reply(request, &fixture_asset, bare_request_query(request).len);
}

static void assets(void)
{
    const bare_route route = {.method = BARE_GET, .path = "/app.css", .access = BARE_PUBLIC, .handler = asset_page};
    const bare_app app = {.routes = &route, .route_count = 1};
    const struct { const char *name, *value, *body, *etag; int code; } cases[] = {
        {"Accept", "*/*", "body{}", "\"abc\"", 200},
        {"Accept-Encoding", "br, gzip", "zipped", "\"abc-gzip\"", 200},
        {"Accept-Encoding", "gzip;q=0, *", "body{}", "\"abc\"", 200},
        {"Accept-Encoding", "*;q=0.5", "zipped", "\"abc-gzip\"", 200},
        {"Accept-Encoding", "br, *;q=0.000", "body{}", "\"abc\"", 200},
        {"If-None-Match", "\"old\", W/\"abc\"", "", "\"abc\"", 304},
        {"If-None-Match", "\"abc-gzip\"", "body{}", "\"abc\"", 200},
    };
    bare_test_response response;
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        const bare_header header = {cases[i].name, cases[i].value};
        bare_test_input input = {.method = BARE_GET, .target = "/app.css", .headers = &header, .header_count = 1};
        assert(bare_test_request(&app, &input, &response) == BARE_OK);
        assert(response.code == cases[i].code && response.body.len == strlen(cases[i].body) &&
               !memcmp(response.body.data, cases[i].body, response.body.len));
        assert(!strcmp(bare_test_header(&response, "ETag").data, cases[i].etag));
        assert(!strcmp(bare_test_header(&response, "Vary").data, "Accept-Encoding"));
        assert(!strcmp(bare_test_header(&response, "Cache-Control").data, "no-cache"));
        bool encoded = !strcmp(cases[i].body, "zipped");
        assert(encoded == (bare_test_header(&response, "Content-Encoding").data != NULL));
        bare_test_response_destroy(&response);
    }
    assert(bare_test_request(&app, &(bare_test_input){.method = BARE_GET, .target = "/app.css?v=abc"},
                             &response) == BARE_OK);
    assert(!strcmp(bare_test_header(&response, "Cache-Control").data, "public, max-age=31536000, immutable"));
    bare_test_response_destroy(&response);
}

static const char large_asset_bytes[1024 * 1024 + 1] = "embedded asset";

static bare_response *large_asset_page(bare_request *request)
{
    static const bare_asset asset = {.content_type = "application/octet-stream",
        .data = {large_asset_bytes, sizeof(large_asset_bytes)}, .etag = "\"large\""};
    return bare_asset_reply(request, &asset, true);
}

static bare_response *large_generated_page(bare_request *request)
{
    return bare_reply(request, 200, "application/octet-stream",
        (bare_str){large_asset_bytes, sizeof(large_asset_bytes)});
}

static void large_assets(void)
{
    const bare_route routes[] = {
        {.method = BARE_GET, .path = "/model", .access = BARE_PUBLIC, .handler = large_asset_page},
        {.method = BARE_GET, .path = "/generated", .access = BARE_PUBLIC, .handler = large_generated_page},
    };
    const bare_app app = {.routes = routes, .route_count = sizeof(routes) / sizeof(*routes)};
    bare_server *server;
    assert(bare_server_start(&app, NULL, &server) == BARE_OK);
    const char *address = bare_server_address(server);
    expect(send_request(address, "HEAD", "/model", "\r\n"), "Content-Length: 1048577", true);
    expect(send_request(address, "GET", "/model", "If-None-Match: \"large\"\r\n\r\n"), " 304 ", true);
    expect(send_request(address, "GET", "/generated", "\r\n"), " 500 ", true);
    int fd = send_request(address, "GET", "/model", "\r\n");
    size_t total = 0;
    for (;;) {
        char block[4096];
        ssize_t received = read(fd, block, sizeof(block));
        assert(received >= 0);
        if (!received) break;
        total += (size_t)received;
    }
    assert(total > sizeof(large_asset_bytes) && total < sizeof(large_asset_bytes) + 4096);
    close(fd);
    assert(bare_server_stop(server, 2000) == BARE_OK && bare_server_destroy(server) == BARE_OK);
}

static void shared_writers(void)
{
    char directory[] = "build/bare-writers-XXXXXX";
    assert(mkdtemp(directory));
    char path[128], alias[128];
    snprintf(path, sizeof(path), "%s/database", directory);
    snprintf(alias, sizeof(alias), "%s/alias", directory);
    bare_db *first, *second;
    assert(bare_db_open(&(bare_db_options){.path = path, .busy_ms = 10}, &first) == BARE_OK);
    assert(!symlink("database", alias));
    assert(bare_db_open(&(bare_db_options){.path = alias, .busy_ms = 10}, &second) == BARE_OK);
    bare_tx *writer, *other;
    assert(bare_tx_begin_write(first, NULL, &writer) == BARE_OK);
    assert(bare_tx_begin_write(second, NULL, &other) == BARE_BUSY);
    assert(bare_db_contention_stats(second).pool == 1 && bare_db_contention_stats(second).sqlite == 0);
    assert(bare_tx_begin_read(second, NULL, &other) == BARE_OK);
    bare_tx_rollback(other);
    assert(bare_tx_commit(writer) == BARE_OK);
    assert(bare_tx_begin_write(second, NULL, &other) == BARE_OK);
    bare_tx_rollback(other);
    assert(bare_db_close(first) == BARE_OK && bare_db_close(second) == BARE_OK);
    assert(!unlink(alias) && !unlink(path) && !rmdir(directory));
}

static void remove_database(const char *directory)
{
    const char *suffixes[] = {"", "-wal", "-shm"};
    char path[128];
    for (size_t i = 0; i < 3; ++i) {
        snprintf(path, sizeof(path), "%s/database%s", directory, suffixes[i]);
        unlink(path);
    }
    assert(!rmdir(directory));
}

static void count_commit(void *context) { ++*(int *)context; }

static const bare_migration notes_schema = {.id = "0001_notes", .sql =
    "CREATE TABLE notes(id INTEGER PRIMARY KEY, title TEXT NOT NULL, score REAL);"
    "CREATE VIRTUAL TABLE docs USING fts5(content);"
    "CREATE TABLE parent(id INTEGER PRIMARY KEY);"
    "CREATE TABLE child(parent INTEGER REFERENCES parent(id) DEFERRABLE INITIALLY DEFERRED);"};

static bare_status count_row(const bare_row *row, void *argument)
{
    (void)row;
    ++*(int *)argument;
    return BARE_OK;
}

static bare_status add_note(bare_tx *tx, void *argument)
{
    (void)argument;
    return bare_tx_exec(tx, "INSERT INTO notes(title) VALUES ('callback')", NULL, 0, NULL);
}

static void db_memory_temp(void)
{
    char directory[] = "build/bare-temp-XXXXXX";
    assert(mkdtemp(directory));
    char path[128];
    snprintf(path, sizeof(path), "%s/database", directory);
    bare_db *db;
    assert(bare_db_open(&(bare_db_options){.path = path, .connections = 1, .memory_temp = true}, &db) == BARE_OK);
    bare_tx *tx;
    assert(bare_tx_begin_write(db, NULL, &tx) == BARE_OK);
    assert(bare_tx_exec(tx, "CREATE TEMP TABLE scratch(n INTEGER)", NULL, 0, NULL) == BARE_OK);
    assert(bare_tx_exec(tx, "INSERT INTO scratch VALUES (1), (2)", NULL, 0, NULL) == BARE_OK);
    int64_t total = 0;
    assert(bare_tx_i64(tx, "SELECT sum(n) FROM scratch", NULL, 0, &total) == BARE_OK && total == 3);
    bare_tx_rollback(tx);
    assert(bare_db_close(db) == BARE_OK);
    char file[160];
    unlink(path);
    snprintf(file, sizeof(file), "%s-wal", path);
    unlink(file);
    snprintf(file, sizeof(file), "%s-shm", path);
    unlink(file);
    assert(!rmdir(directory));
}

static void db_helpers(void)
{
    char directory[] = "build/bare-helpers-XXXXXX";
    assert(mkdtemp(directory));
    char path[128];
    snprintf(path, sizeof(path), "%s/database", directory);
    int committed = 0;
    bare_db *db;
    assert(bare_db_open(&(bare_db_options){.path = path, .connections = 2, .busy_ms = 20,
        .committed = count_commit, .commit_context = &committed}, &db) == BARE_OK);
    assert(bare_db_migrate(db, &notes_schema, 1, BARE_MIGRATE_APPLY, NULL, NULL) == BARE_OK);
    committed = 0;

    bare_tx *tx;
    assert(bare_tx_begin_write(db, NULL, &tx) == BARE_OK);
    assert(bare_tx_last_insert_id(tx) == 0);
    const bare_value first = bare_text(BARE_STR("first \"quoted\"\n"));
    assert(bare_tx_exec(tx, "INSERT INTO notes(title, score) VALUES (?1, 1.5)", &first, 1, NULL) == BARE_OK);
    assert(bare_tx_last_insert_id(tx) == 1 && bare_tx_changes(tx) == 1);
    assert(bare_tx_exec(tx, "INSERT INTO notes(title) VALUES ('second')", NULL, 0, NULL) == BARE_OK);
    assert(bare_tx_last_insert_id(tx) == 2);
    int64_t changed = 0;
    assert(bare_tx_exec(tx, "UPDATE notes SET title = title", NULL, 0, &changed) == BARE_OK);
    assert(changed == 2 && bare_tx_changes(tx) == 2);

    int64_t number = -1;
    assert(bare_tx_i64(tx, "SELECT count(*) FROM notes", NULL, 0, &number) == BARE_OK && number == 2);
    assert(bare_tx_changes(tx) == 0);
    const bare_value missing = bare_i64(99), second_id = bare_i64(2);
    assert(bare_tx_i64(tx, "SELECT id FROM notes WHERE id = ?1", &missing, 1, &number) == BARE_NOT_FOUND);
    assert(bare_tx_i64(tx, "SELECT score FROM notes WHERE id = ?1", &second_id, 1, &number) == BARE_NOT_FOUND);
    assert(bare_tx_i64(tx, "SELECT title FROM notes WHERE id = ?1", &second_id, 1, &number) == BARE_INVALID);
    assert(bare_tx_i64(tx, "SELECT id FROM notes ORDER BY id DESC", NULL, 0, &number) == BARE_OK && number == 2);

    char text[16] = "x", tiny[6] = "x";
    assert(bare_tx_text(tx, "SELECT title FROM notes WHERE id = ?1", &second_id, 1, text, sizeof(text)) == BARE_OK);
    assert(!strcmp(text, "second"));
    assert(bare_tx_text(tx, "SELECT title FROM notes WHERE id = ?1", &second_id, 1, tiny, sizeof(tiny)) ==
           BARE_TOO_LARGE && !tiny[0]);
    assert(bare_tx_text(tx, "SELECT title FROM notes WHERE id = ?1", &missing, 1, text, sizeof(text)) ==
           BARE_NOT_FOUND && !text[0]);
    assert(bare_tx_text(tx, "SELECT NULL", NULL, 0, text, sizeof(text)) == BARE_NOT_FOUND);
    assert(bare_tx_text(tx, "SELECT 7", NULL, 0, text, sizeof(text)) == BARE_INVALID);

    int rows = 0;
    assert(bare_tx_row(tx, "SELECT title FROM notes ORDER BY id", NULL, 0, count_row, &rows) == BARE_OK);
    assert(rows == 1);
    assert(bare_tx_row(tx, "SELECT title FROM notes WHERE id = ?1", &missing, 1, count_row, &rows) ==
           BARE_NOT_FOUND && rows == 1);

    char *json = NULL;
    size_t length = 0;
    assert(bare_tx_json(tx, "SELECT id, title, score, 1e999 AS big FROM notes ORDER BY id", NULL, 0,
                        &json, &length) == BARE_OK);
    const char *expected = "[{\"id\":1,\"title\":\"first \\\"quoted\\\"\\n\",\"score\":1.5,\"big\":null},"
                           "{\"id\":2,\"title\":\"second\",\"score\":null,\"big\":null}]";
    assert(json && length == strlen(expected) && !strcmp(json, expected));
    free(json);
    assert(bare_tx_json(tx, "SELECT id FROM notes WHERE id = ?1", &missing, 1, &json, NULL) == BARE_OK);
    assert(!strcmp(json, "[]"));
    free(json);
    assert(bare_tx_json(tx, "SELECT x'00' AS data", NULL, 0, &json, &length) == BARE_INVALID && !json);
    assert(bare_tx_json(tx, "SELECT CAST(x'ff' AS TEXT) AS bad", NULL, 0, &json, &length) == BARE_INVALID && !json);

    sqlite3 *raw = bare_tx_sqlite(tx);
    assert(raw);
    assert(sqlite3_exec(raw, "INSERT INTO docs(content) VALUES ('hello world')", NULL, NULL, NULL) == SQLITE_OK);
    assert(bare_tx_last_insert_id(tx) == sqlite3_last_insert_rowid(raw));
    const char *control[] = {"COMMIT", "ROLLBACK", "BEGIN", "SAVEPOINT s", "RELEASE s", "PRAGMA query_only=0"};
    for (size_t i = 0; i < sizeof(control) / sizeof(*control); ++i)
        assert(sqlite3_exec(raw, control[i], NULL, NULL, NULL) != SQLITE_OK);
    assert(bare_tx_commit(tx) == BARE_OK && committed == 1);

    assert(bare_tx_begin_read(db, NULL, &tx) == BARE_OK);
    raw = bare_tx_sqlite(tx);
    sqlite3_stmt *statement;
    assert(sqlite3_prepare_v2(raw, "SELECT rowid FROM docs WHERE docs MATCH 'hello'", -1, &statement, NULL) == SQLITE_OK);
    assert(sqlite3_step(statement) == SQLITE_ROW && sqlite3_column_int64(statement, 0) == 1);
    sqlite3_finalize(statement);
    assert((sqlite3_exec(raw, "INSERT INTO notes(title) VALUES ('raw')", NULL, NULL, NULL) & 255) == SQLITE_READONLY);
    assert(sqlite3_exec(raw, "INSERT INTO docs(content) VALUES ('raw')", NULL, NULL, NULL) != SQLITE_OK);
    assert(bare_tx_exec(tx, "INSERT INTO notes(title) VALUES ('raw')", NULL, 0, NULL) == BARE_INVALID);
    assert(bare_tx_last_insert_id(tx) == 0);
    assert(bare_tx_commit(tx) == BARE_OK && committed == 1);

    /* The same pooled connection accepts writes again after the read. */
    assert(bare_tx_begin_write(db, NULL, &tx) == BARE_OK);
    assert(bare_tx_sqlite(tx) == raw);
    assert(sqlite3_exec(raw, "INSERT INTO notes(title) VALUES ('raw')", NULL, NULL, NULL) == SQLITE_OK);
    bare_tx_rollback(tx);
    assert(committed == 1);
    assert(bare_db_write(db, NULL, add_note, NULL) == BARE_OK && committed == 2);
    assert(bare_db_read(db, NULL, add_note, NULL) == BARE_INVALID && committed == 2);
    assert(bare_db_close(db) == BARE_OK);
    remove_database(directory);
}

typedef struct {
    bare_db *db, *other;
    bare_tx *guard_tx;
    sqlite3 *guard_handle;
    int closed;
} request_db;

static bare_status db_guard(bare_request *request, bare_access access)
{
    (void)access;
    request_db *state = bare_request_app_context(request);
    bare_tx *tx;
    int64_t count;
    bare_status status = bare_request_tx(request, state->db, false, &tx);
    if (status == BARE_OK) status = bare_tx_i64(tx, "SELECT count(*) FROM notes", NULL, 0, &count);
    state->guard_tx = tx;
    state->guard_handle = status == BARE_OK ? bare_tx_sqlite(tx) : NULL;
    return status;
}

static bare_status write_note(bare_request *request, const char *title, bare_tx **out)
{
    request_db *state = bare_request_app_context(request);
    const bare_value value = bare_text((bare_str){title, strlen(title)});
    bare_status status = bare_request_tx(request, state->db, true, out);
    return status == BARE_OK ? bare_tx_exec(*out, "INSERT INTO notes(title) VALUES (?1)", &value, 1, NULL) : status;
}

static bare_response *tx_shared(bare_request *request)
{
    request_db *state = bare_request_app_context(request);
    bare_tx *tx;
    assert(bare_request_tx(request, state->db, false, &tx) == BARE_OK && tx == state->guard_tx);
    assert(write_note(request, "kept", &tx) == BARE_OK);
    assert(tx == state->guard_tx && bare_tx_sqlite(tx) == state->guard_handle);
    bare_tx *again;
    assert(bare_request_tx(request, state->db, false, &again) == BARE_OK && again == tx);
    return bare_reply(request, 200, "text/plain", BARE_STR("ok"));
}

static bare_response *tx_reject(bare_request *request)
{
    bare_tx *tx;
    assert(write_note(request, "dropped", &tx) == BARE_OK);
    return bare_error(request, BARE_CONFLICT);
}

static bare_stream_result stream_end(void *context, bare_stream_buffer *buffer)
{
    (void)context;
    (void)buffer;
    return BARE_STREAM_END;
}

static void tx_stream_closed(void *context)
{
    ++((request_db *)context)->closed;
}

static bare_response *tx_orphan(bare_request *request)
{
    bare_tx *tx;
    assert(write_note(request, "orphan", &tx) == BARE_OK);
    assert(bare_tx_exec(tx, "INSERT INTO child VALUES (404)", NULL, 0, NULL) == BARE_OK);
    return bare_stream(request, "text/plain", 10, stream_end, tx_stream_closed, bare_request_app_context(request));
}

static bare_response *tx_stream(bare_request *request)
{
    bare_tx *tx;
    assert(write_note(request, "streamed", &tx) == BARE_OK);
    return bare_stream(request, "text/plain", 10, stream_end, tx_stream_closed, bare_request_app_context(request));
}

static bare_response *tx_early(bare_request *request)
{
    request_db *state = bare_request_app_context(request);
    bare_tx *tx;
    assert(write_note(request, "early", &tx) == BARE_OK);
    assert(bare_request_tx_finish(request, true) == BARE_OK);
    assert(bare_request_tx_finish(request, true) == BARE_OK);
    assert(bare_request_tx(request, state->other, false, &tx) == BARE_INVALID && !tx);
    assert(bare_request_tx(request, state->db, false, &tx) == BARE_OK);
    int64_t count;
    assert(bare_tx_i64(tx, "SELECT count(*) FROM notes WHERE title = 'early'", NULL, 0, &count) == BARE_OK);
    assert(count == 1);
    return bare_reply(request, 200, "text/plain", BARE_STR("ok"));
}

static int64_t count_titles(bare_db *db, const char *title)
{
    bare_tx *tx;
    int64_t count = -1;
    const bare_value value = bare_text((bare_str){title, strlen(title)});
    assert(bare_tx_begin_read(db, NULL, &tx) == BARE_OK);
    assert(bare_tx_i64(tx, "SELECT count(*) FROM notes WHERE title = ?1", &value, 1, &count) == BARE_OK);
    bare_tx_rollback(tx);
    return count;
}

static void request_transactions(void)
{
    char directory[] = "build/bare-request-tx-XXXXXX";
    assert(mkdtemp(directory));
    char path[128];
    snprintf(path, sizeof(path), "%s/database", directory);
    int committed = 0;
    request_db state = {0};
    assert(bare_db_open(&(bare_db_options){.path = path, .connections = 2, .busy_ms = 20,
        .committed = count_commit, .commit_context = &committed}, &state.db) == BARE_OK);
    assert(bare_db_open(&(bare_db_options){.path = ":memory:"}, &state.other) == BARE_OK);
    assert(bare_db_migrate(state.db, &notes_schema, 1, BARE_MIGRATE_APPLY, NULL, NULL) == BARE_OK);
    committed = 0;
    const bare_route routes[] = {
        {.method = BARE_GET, .path = "/shared", .access = BARE_SESSION, .handler = tx_shared},
        {.method = BARE_GET, .path = "/reject", .access = BARE_SESSION, .handler = tx_reject},
        {.method = BARE_GET, .path = "/orphan", .access = BARE_SESSION, .handler = tx_orphan},
        {.method = BARE_GET, .path = "/stream", .access = BARE_SESSION, .handler = tx_stream},
        {.method = BARE_GET, .path = "/early", .access = BARE_SESSION, .handler = tx_early},
    };
    const bare_app app = {.routes = routes, .route_count = sizeof(routes) / sizeof(*routes),
        .authorize = db_guard, .context = &state};
    const struct { const char *target, *title; int code, commits, closed; int64_t rows; } cases[] = {
        {"/shared", "kept", 200, 1, 0, 1},
        {"/reject", "dropped", 409, 1, 0, 0},
        {"/orphan", "orphan", 409, 1, 1, 0},
        {"/stream", "streamed", 200, 2, 2, 1},
        {"/early", "early", 200, 3, 2, 1},
    };
    bare_test_response response;
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        bare_test_input input = {.method = BARE_GET, .target = cases[i].target};
        assert(bare_test_request(&app, &input, &response) == BARE_OK);
        assert(response.code == cases[i].code && committed == cases[i].commits);
        /* Finished before the response starts: visible from another connection. */
        assert(count_titles(state.db, cases[i].title) == cases[i].rows);
        bare_test_response_destroy(&response);
        assert(state.closed == cases[i].closed);
    }
    assert(bare_db_close(state.db) == BARE_OK && bare_db_close(state.other) == BARE_OK);
    remove_database(directory);
}

static void session_store(void)
{
    bare_db *db;
    assert(bare_db_open(&(bare_db_options){.path = ":memory:"}, &db) == BARE_OK);
    const bare_migration schema = {.id = "0001_sessions", .sql = BARE_SESSION_SCHEMA};
    assert(bare_db_migrate(db, &schema, 1, BARE_MIGRATE_APPLY, NULL, NULL) == BARE_OK);
    bare_session_ticket ticket;
    assert(bare_session_prepare(&ticket) == BARE_OK);
    assert(strcmp(ticket.token, ticket.digest) && strcmp(ticket.token, ticket.csrf));
    bare_str digest = {ticket.digest, BARE_SECRET_LENGTH};
    bare_tx *tx;
    assert(bare_tx_begin_write(db, NULL, &tx) == BARE_OK);
    assert(bare_session_create(tx, &ticket, 42, 100) == BARE_OK);
    assert(bare_tx_commit(tx) == BARE_OK);
    assert(bare_tx_begin_read(db, NULL, &tx) == BARE_OK);
    bare_session_record session;
    assert(bare_session_read(tx, digest, 100, &session) == BARE_UNAUTHENTICATED);
    assert(bare_session_read(tx, digest, 99, &session) == BARE_OK && session.user_id == 42);
    assert(bare_session_csrf(session.csrf, (bare_str){ticket.csrf, BARE_SECRET_LENGTH}));
    assert(!bare_session_csrf(session.csrf, (bare_str){ticket.token, BARE_SECRET_LENGTH}));
    bare_tx_rollback(tx);
    assert(bare_tx_begin_write(db, NULL, &tx) == BARE_OK);
    bool removed;
    assert(bare_session_revoke(tx, digest, 1, 99, &removed) == BARE_OK && !removed);
    assert(bare_session_revoke(tx, digest, 42, 99, &removed) == BARE_OK && removed);
    assert(bare_session_revoke(tx, digest, 42, 99, &removed) == BARE_OK && !removed);
    assert(bare_tx_commit(tx) == BARE_OK);
    bare_session_clear(&ticket);
    assert(ticket.token[0] == '\0' && bare_db_close(db) == BARE_OK);
}

static bare_response *echo_id(bare_request *request)
{
    return bare_reply(request, 200, "text/plain", bare_request_param(request, "id"));
}

static void named_urls(void)
{
    const bare_route route = {.method = BARE_GET, .path = "/item/{id}", .name = "item.show",
        .access = BARE_PUBLIC, .handler = echo_id};
    const bare_app app = {.routes = &route, .route_count = 1, .public_origin = "https://example.test:8443"};
    bare_url_param path = {"id", BARE_STR("München %#?")};
    const bare_url_param query[] = {{"q", BARE_STR("one+two &")}, {"q", BARE_STR("")}};
    bare_url_options options = {.path = &path, .path_count = 1, .query = query, .query_count = 2};
    char url[128];
    bare_str view;
    assert(bare_url_for(&app, "item.show", &options, url, sizeof(url), &view) == BARE_OK);
    assert(view.data == url && view.len == strlen(url));
    assert(!strcmp(url, "/item/M%C3%BCnchen%20%25%23%3F?q=one%2Btwo%20%26&q="));
    bare_test_response response;
    assert(bare_test_request(&app, &(bare_test_input){.method = BARE_GET, .target = url}, &response) == BARE_OK);
    assert(response.code == 200 && response.body.len == path.value.len &&
           !memcmp(response.body.data, path.value.data, path.value.len));
    bare_test_response_destroy(&response);
    options.absolute = true;
    assert(bare_url_for(&app, "item.show", &options, url, sizeof(url), NULL) == BARE_OK);
    assert(!strcmp(url, "https://example.test:8443/item/M%C3%BCnchen%20%25%23%3F?q=one%2Btwo%20%26&q="));
    assert(bare_url_for(&app, "item.show", &options, url, 32, &view) == BARE_TOO_LARGE);
    assert(!url[0] && !view.data);
    assert(bare_url_for(&app, "item.show", NULL, url, sizeof(url), NULL) == BARE_BAD_INPUT);
    assert(bare_url_for(&app, "missing", NULL, url, sizeof(url), NULL) == BARE_NOT_FOUND);
    path.value = BARE_STR("next/page");
    assert(bare_url_for(&app, "item.show", &options, url, sizeof(url), NULL) == BARE_BAD_INPUT);
    const char *bad[] = {"/item/%2F", "/item/%5c", "/item/%2e.", "/item/%00", "/item/%2"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        assert(bare_test_request(&app, &(bare_test_input){.method = BARE_GET, .target = bad[i]}, &response) == BARE_OK);
        assert(response.code == 404);
        bare_test_response_destroy(&response);
    }
    bare_route duplicate[] = {route, route};
    duplicate[1].method = BARE_POST;
    assert(bare_app_check(&(bare_app){.routes = duplicate, .route_count = 2}) == BARE_CONFLICT);
    assert(bare_app_check(&(bare_app){.routes = &route, .route_count = 1,
        .public_origin = "https://example.test/path"}) == BARE_INVALID);
}

#define FIXTURE_CSRF "4444444444444444444444444444444444444444444444444444444444444444"

static bare_status csrf_guard(bare_request *request, bare_access access)
{
    bare_str cookie = bare_request_cookie(request, "session");
    if (cookie.len == 5 && !memcmp(cookie.data, "error", 5)) return BARE_BUSY;
    if (access == BARE_API_TOKEN || cookie.len != 5 || memcmp(cookie.data, "valid", 5))
        return BARE_UNAUTHENTICATED;
    return bare_request_set_csrf(request, BARE_STR(FIXTURE_CSRF));
}

static bare_response *who(bare_request *request)
{
    return bare_reply(request, 200, "text/plain",
                      bare_request_csrf(request).data ? BARE_STR("member") : BARE_STR("guest"));
}

static void optional_session(void)
{
    const bare_route routes[] = {
        {.method = BARE_GET, .path = "/", .access = BARE_OPTIONAL_SESSION, .handler = who},
        {.method = BARE_POST, .path = "/", .access = BARE_OPTIONAL_SESSION, .handler = who},
    };
    const bare_app app = {.routes = routes, .route_count = 2, .authorize = csrf_guard,
        .protect_session_writes = true};
    const bare_header valid[] = {{"Cookie", "session=valid"}, {"X-CSRF-Token", FIXTURE_CSRF}};
    const bare_header error = {"Cookie", "session=error"}, expired = {"Cookie", "session=gone"};
    const struct { bare_method method; const bare_header *headers; size_t count; int code; const char *body; } cases[] = {
        {BARE_GET, NULL, 0, 200, "guest"},
        {BARE_GET, valid, 1, 200, "member"},
        {BARE_GET, &error, 1, 503, NULL},
        {BARE_POST, &expired, 1, 200, "guest"},
        {BARE_POST, valid, 1, 403, NULL},
        {BARE_POST, valid, 2, 200, "member"},
    };
    bare_test_response response;
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        bare_test_input input = {.method = cases[i].method, .target = "/", .headers = cases[i].headers,
                                 .header_count = cases[i].count};
        assert(bare_test_request(&app, &input, &response) == BARE_OK && response.code == cases[i].code);
        assert(!cases[i].body || !strcmp(response.body.data, cases[i].body));
        assert(!bare_test_header(&response, "Cache-Control").data);
        bare_test_response_destroy(&response);
    }
    size_t length;
    char *explained = bare_explain_route(&app, BARE_GET, "/", &length);
    assert(explained && strstr(explained, "\"optional_session\""));
    free(explained);
}

static void session_write_protection(void)
{
    const bare_route routes[] = {
        {.method = BARE_POST, .path = "/write", .access = BARE_SESSION, .handler = ping},
        {.method = BARE_GET, .path = "/write", .access = BARE_SESSION, .handler = ping},
        {.method = BARE_POST, .path = "/public", .access = BARE_PUBLIC, .handler = ping},
    };
    const bare_app app = {.routes = routes, .route_count = 3, .authorize = csrf_guard,
        .protect_session_writes = true};
    bare_header headers[] = {{"Cookie", "session=valid"}, {"Content-Type", "application/x-www-form-urlencoded"},
        {"X-CSRF-Token", FIXTURE_CSRF}, {"x-csrf-token", FIXTURE_CSRF}};
    const struct { bare_str body; size_t headers; int code; } cases[] = {
        {BARE_STR(""), 0, 401},
        {BARE_STR("title=Example"), 2, 403},
        {BARE_STR("csrf=wrong"), 2, 403},
        {BARE_STR("csrf=" FIXTURE_CSRF "&%63srf=" FIXTURE_CSRF), 2, 403},
        {BARE_STR("%63srf=" FIXTURE_CSRF "&title=Example"), 2, 200},
        {BARE_STR(""), 3, 200},
    };
    bare_test_response response;
    bare_test_input input = {.method = BARE_POST, .target = "/write", .headers = headers};
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        input.header_count = cases[i].headers;
        input.body = cases[i].body;
        assert(bare_test_request(&app, &input, &response) == BARE_OK);
        assert(response.code == cases[i].code);
        bare_test_response_destroy(&response);
    }
    input.header_count = 4;
    assert(bare_test_request(&app, &input, &response) == BARE_BAD_INPUT);
    input.header_count = 1;
    input.method = BARE_GET;
    assert(bare_test_request(&app, &input, &response) == BARE_OK && response.code == 200);
    bare_test_response_destroy(&response);
    input.method = BARE_POST;
    input.target = "/public";
    assert(bare_test_request(&app, &input, &response) == BARE_OK && response.code == 200);
    bare_test_response_destroy(&response);
}

static bare_response *client(bare_request *request)
{
    bare_str ip = bare_request_client_ip(request);
    char body[96];
    int size = snprintf(body, sizeof(body), "client=%.*s;", (int)ip.len, ip.data ? ip.data : "");
    return bare_reply(request, 200, "text/plain", (bare_str){body, (size_t)size});
}

static void proxies_and_machines(void)
{
    bare_rate_limiter *limit;
    assert(bare_rate_open(&(bare_rate_options){.requests = 1, .window_ms = 60000, .capacity = 8}, &limit) == BARE_OK);
    const bare_layer layers[] = {bare_rate_limit(limit)};
    const bare_route routes[] = {
        {.method = BARE_GET, .path = "/client", .access = BARE_PUBLIC, .handler = client},
        {.method = BARE_GET, .path = "/limited", .access = BARE_PUBLIC, .handler = client,
         .layers = layers, .layer_count = 1},
        {.method = BARE_POST, .path = "/hook", .access = BARE_PUBLIC, .handler = ping, .machine = true},
        {.method = BARE_POST, .path = "/ping", .access = BARE_PUBLIC, .handler = ping},
    };
    const bare_app app = {.routes = routes, .route_count = 4};
    bare_server *server;
    const char *invalid[] = {"127.0.0.1,", "127.0.0.1,,::1", "localhost", "10.0.0.0/8"};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i)
        assert(bare_server_start(&app, &(bare_server_options){.trusted_proxies = invalid[i]}, &server) == BARE_INVALID);
    assert(bare_server_start(&app, NULL, &server) == BARE_OK);
    const char *address = bare_server_address(server);
    expect(send_request(address, "GET", "/client", "X-Forwarded-For: 203.0.113.9\r\n\r\n"),
           "client=127.0.0.1;", true);
    expect(send_request(address, "POST", "/hook", "Content-Type: application/x-www-form-urlencoded\r\n"
                        "Content-Length: 3\r\n\r\na=1"), "pong", true);
    expect(send_request(address, "POST", "/hook", "Cookie: a=b\r\nContent-Length: 0\r\n\r\n"), " 403 ", true);
    expect(send_request(address, "POST", "/hook", "Origin: http://evil.test\r\nContent-Length: 0\r\n\r\n"),
           " 403 ", true);
    expect(send_request(address, "POST", "/ping", "Content-Length: 0\r\n\r\n"), " 403 ", true);
    assert(bare_server_stop(server, 2000) == BARE_OK && bare_server_destroy(server) == BARE_OK);

    assert(bare_server_start(&app, &(bare_server_options){.trusted_proxies = "::1, 127.0.0.1"}, &server) == BARE_OK);
    address = bare_server_address(server);
    const struct { const char *headers, *expected; } cases[] = {
        {"\r\n", "client=127.0.0.1;"},
        {"X-Forwarded-For: 203.0.113.9\r\n\r\n", "client=203.0.113.9;"},
        {"X-Forwarded-For: 198.51.100.1, 203.0.113.9\r\n\r\n", "client=203.0.113.9;"},
        {"X-Forwarded-For: 2001:db8::7 ,127.0.0.1, ::ffff:127.0.0.1\r\n\r\n", "client=2001:db8::7;"},
        {"X-Forwarded-For: 198.51.100.1, unknown\r\n\r\n", "client=127.0.0.1;"},
        {"X-Forwarded-For: 198.51.100.1\r\nX-Forwarded-For: 203.0.113.9\r\n\r\n", " 400 "},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i)
        expect(send_request(address, "GET", "/client", cases[i].headers), cases[i].expected, true);
    expect(send_request(address, "GET", "/limited", "X-Forwarded-For: 203.0.113.9\r\n\r\n"), "client=", true);
    expect(send_request(address, "GET", "/limited", "X-Forwarded-For: 203.0.113.10\r\n\r\n"), "client=", true);
    expect(send_request(address, "GET", "/limited", "X-Forwarded-For: 203.0.113.9\r\n\r\n"), " 429 ", true);
    assert(bare_server_stop(server, 2000) == BARE_OK && bare_server_destroy(server) == BARE_OK);
    bare_rate_close(limit);

    bare_test_response response;
    assert(bare_test_request(&app, &(bare_test_input){.method = BARE_GET, .target = "/client"}, &response) == BARE_OK);
    assert(!strcmp(response.body.data, "client=;"));
    bare_test_response_destroy(&response);
    size_t length;
    char *explained = bare_explain_route(&app, BARE_POST, "/hook", &length);
    assert(explained && strstr(explained, "\"machine\": true"));
    free(explained);
}

int main(void)
{
    trace_backpressure();
    logger_backpressure();
    metrics_queue_wait();
    middleware();
    assets();
    large_assets();
    shared_writers();
    db_helpers();
    db_memory_temp();
    request_transactions();
    session_store();
    session_write_protection();
    optional_session();
    proxies_and_machines();
    named_urls();
    websocket_transport();
    websocket_topics();
    file_transport();
    blob_transport();
    fixture state = {.mutex = PTHREAD_MUTEX_INITIALIZER, .main = pthread_self()};
    const bare_route routes[] = {
        {.method = BARE_GET, .path = "/ping", .access = BARE_PUBLIC, .handler = ping},
        {.method = BARE_GET, .path = "/hold", .access = BARE_PUBLIC, .handler = hold},
        {.method = BARE_GET, .path = "/stream", .access = BARE_PUBLIC, .handler = stream},
        {.method = BARE_GET, .path = "/host", .access = BARE_PUBLIC, .handler = host},
        {.method = BARE_POST, .path = "/ping", .access = BARE_PUBLIC, .handler = ping},
        {.method = BARE_PATCH, .path = "/ping", .access = BARE_PUBLIC, .handler = ping},
        {.method = BARE_GET, .path = "/item/{id}", .access = BARE_PUBLIC, .handler = echo_id},
    };
    bare_app app = {.routes = routes, .route_count = sizeof(routes) / sizeof(*routes), .context = &state};
    const bare_route conflicting[] = {
        {.method = BARE_GET, .path = "/thing/example", .access = BARE_PUBLIC, .handler = ping},
        {.method = BARE_GET, .path = "/thing/{id}", .access = BARE_PUBLIC, .handler = ping},
    };
    assert(bare_app_check(&(bare_app){.routes = conflicting, .route_count = 2}) == BARE_CONFLICT);
    bare_test_response response;
    assert(bare_test_request(&app, &(bare_test_input){.method = BARE_GET, .target = "/ping"},
                             &response) == BARE_OK);
    assert(response.code == 200 && !strcmp(response.body.data, "pong"));
    bare_test_response_destroy(&response);

    bare_server_options options = {.workers = 1, .queue_depth = 1, .max_body = 32,
                                   .max_connections = 4, .receive_ms = 600, .trace_capacity = 3,
                                   .dispatch_to_host = dispatch_host, .host_context = &state};
    bare_server *first, *second;
    assert(bare_server_start(&app, &options, &first) == BARE_OK);
    assert(bare_server_start(&app, NULL, &second) == BARE_OK);
    const char *address = bare_server_address(first);
    assert(strcmp(address, bare_server_address(second)));
    expect(send_request(bare_server_address(second), "GET", "/ping", "\r\n"), "pong", true);
    expect(send_request(address, "GET", "/item/M%C3%BCnchen%20%25", "\r\n"), "München %", true);
    expect(send_request(address, "GET", "/ping", "Host: fake\r\n\r\n"), " 400 ", true);
    expect(send_request(address, "POST", "/ping", "Content-Length: 0\r\n\r\n"), " 403 ", true);
    expect(send_request(address, "POST", "/ping", "Content-Length: 999\r\n\r\n"), " 413 ", true);
    char origin[128];
    snprintf(origin, sizeof(origin), "Origin: http://%s\r\nContent-Length: 0\r\n\r\n", address);
    expect(send_request(address, "PATCH", "/ping", origin), "pong", true);
    expect(send_request(address, "HEAD", "/ping", "\r\n"), "Content-Length: 4", true);
    expect(send_request(address, "OPTIONS", "/ping", "\r\n"), "Allow: GET, POST, PATCH, HEAD, OPTIONS", true);

    int slow[4];
    for (size_t i = 0; i < 4; ++i) {
        slow[i] = open_connection(address);
        assert(write(slow[i], "GET /ping HTTP/1.1\r\n", 20) == 20);
    }
    for (unsigned i = 0; i < 1000 && bare_server_metrics(first).connections < 4; ++i) pause_ms();
    assert(bare_server_metrics(first).connections == 4);
    int over_limit = open_connection(address);
    char byte;
    assert(read(over_limit, &byte, 1) == 0);
    close(over_limit);
    assert(bare_server_metrics(first).connection_rejects > 0);
    for (size_t i = 0; i < 4; ++i) {
        assert(read(slow[i], &byte, 1) == 0);
        close(slow[i]);
    }

    int idle = send_request(address, "GET", "/stream", "\r\n");
    expect(idle, "data: alive", false);
    expect(send_request(address, "GET", "/ping", "\r\n"), "pong", true);
    close(idle);
    for (unsigned i = 0; i < 3000 && !atomic_load(&state.closed); ++i) pause_ms();
    assert(atomic_load(&state.closed) == 1);

    expect(send_request(address, "GET", "/host", "\r\n"), "pong", true);
    assert(!atomic_load(&state.host_done));
    pthread_mutex_lock(&state.mutex);
    assert(state.task);
    bare_host_task task = state.task;
    void *argument = state.argument;
    pthread_mutex_unlock(&state.mutex);

    int worker = send_request(address, "GET", "/hold", "\r\n");
    wait_flag(&state.entered);
    int queued = send_request(address, "GET", "/ping", "\r\n");
    for (unsigned i = 0; i < 3000 && !bare_server_metrics(first).queued; ++i) pause_ms();
    assert(bare_server_metrics(first).queued == 1);
    expect(send_request(address, "GET", "/ping", "\r\n"), " 503 ", true);
    close(worker);
    wait_flag(&state.cancelled);
    assert(bare_server_stop(first, 10) == BARE_DEADLINE);
    assert(bare_server_destroy(first) == BARE_BUSY);
    atomic_store(&state.unblock, true);
    assert(bare_server_stop(first, 10) == BARE_DEADLINE);
    task(argument);
    assert(atomic_load(&state.host_done));
    assert(bare_server_stop(first, 2000) == BARE_OK);
    assert(bare_server_metrics(first).rejected >= 1);
    bare_trace entries[4];
    assert(bare_server_traces(first, entries, 4) == 3);
    assert(bare_server_traces(second, entries, 4) == 0);
    close(queued);
    assert(bare_server_destroy(first) == BARE_OK);
    assert(bare_server_stop(second, 2000) == BARE_OK);
    assert(bare_server_destroy(second) == BARE_OK);
    pthread_mutex_destroy(&state.mutex);
    puts("runtime: middleware, sessions, WebSockets, topics, files, diagnostics, dispatch, limits and shutdown pass");
    return 0;
}
