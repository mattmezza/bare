#include "internal.h"
#include "websocket.h"
#include "bare_debug.h"
#include "bare_log.h"
#include "io/spool.h"
#include "telemetry/metrics.h"
#include "files.h"

#include <arpa/inet.h>
#include <errno.h>
#include <event2/buffer.h>
#include <event2/bufferevent.h>
#include <event2/event.h>
#include <event2/http.h>
#ifdef BARE_ENABLE_TLS
#include <event2/bufferevent_ssl.h>
#include <openssl/ssl.h>
#endif
#include <event2/keyvalq_struct.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

typedef struct network_peer network_peer;
typedef struct { int family; unsigned char bytes[16]; } ip_address;

typedef struct request_work {
    bare_request request;
    bare_server *server;
    struct request_work *next, *queued_next;
    struct evhttp_request *http, *orphan;
    bare_ws *websocket;
    bare_spool *download;
    size_t file_offset, file_remaining;
    struct event *peer_closed;
    uint64_t accepted, received, queued_at, started, finished, sending, next_tick;
    network_peer *peer;
    unsigned host_tasks;
    int response_code;
    bool done, streaming, ending, waiting_spool;
} request_work;

struct network_peer {
    bare_server *server;
    struct evhttp_connection *connection;
    network_peer *next;
    request_work *work;
    uint64_t accepted;
    bool complete_request;
    bool paused;
    bare_spool *upload;
    size_t upload_size;
};

/* One allocation per bare_server_publish: the topic, then the payload. */
typedef struct published {
    struct published *next;
    bare_ws_message_type type;
    size_t topic_length, payload_length;
    char bytes[];
} published;

typedef struct {
    published *head, *tail;
    unsigned count;
    size_t bytes;
} publish_queue;

struct bare_server {
    const bare_app *app;
    bare_server_options options;
    char address[32], host[256], origin[272];
    struct event_base *base;
    struct evhttp *http;
    bare_spool_pool *uploads;
    bool accept_uploads;
#ifdef BARE_ENABLE_TLS
    SSL_CTX *tls;
#endif
    struct evhttp_bound_socket *listener;
    struct event *wake_event, *timer;
    int wake[2];
    pthread_t reactor;
    pthread_t *workers;
    unsigned workers_started;
    pthread_mutex_t mutex;
    pthread_cond_t changed;
    bool stopping, finished, joined;
    bare_metrics metrics;
    bare_http_latency *latency;
    bare_logger *own_logger;
    bare_trace *traces;
    size_t trace_count, trace_next;
    network_peer *peers;
    bare_ws_topics *topics; /* Reactor only. */
    publish_queue publishing; /* Guarded by mutex. */
    request_work *head, *tail, *inflight;
    unsigned inflight_count;
    ip_address proxies[16];
    size_t proxy_count;
};

static void wake_reactor(bare_server *server)
{
    ssize_t result;
    do {
        result = write(server->wake[1], "", 1);
    } while (result < 0 && errno == EINTR);
}

static void wake_for_disk(void *context) { wake_reactor(context); }

static void begin_request_trace(bare_server *server, bare_request *request)
{
    if (!server->options.tracer) return;
    bare_trace_context parent = {0};
    if (server->options.trust_traceparent)
        bare_trace_parse(bare_request_header(request, "traceparent"), &parent);
    bare_span span;
    if (!bare_span_begin(server->options.tracer, bare_method_name(request->method), BARE_SPAN_SERVER, parent, &span))
        return;
    request->span = bare_request_alloc(request, sizeof(span));
    if (request->span) *request->span = span;
}

static void *worker_main(void *argument)
{
    bare_server *server = argument;
    pthread_mutex_lock(&server->mutex);
    for (;;) {
        while (!server->head && !server->stopping) {
            pthread_cond_wait(&server->changed, &server->mutex);
        }
        request_work *work = server->head;
        if (!work) {
            break;
        }
        server->head = work->queued_next;
        if (!server->head) {
            server->tail = NULL;
        }
        --server->metrics.queued;
        ++server->metrics.active;
        pthread_mutex_unlock(&server->mutex);

        work->started = bare_now_ms();
        begin_request_trace(server, &work->request);
        work->request.response = bare_dispatch(&work->request);
        work->finished = bare_now_ms();

        pthread_mutex_lock(&server->mutex);
        --server->metrics.active;
        work->done = true;
        wake_reactor(server);
    }
    pthread_mutex_unlock(&server->mutex);
    return NULL;
}

typedef struct {
    request_work *work;
    bare_host_task task;
    void *argument;
} host_call;

static void run_host_task(void *argument)
{
    host_call *call = argument;
    request_work *work = call->work;
    bare_server *server = work->server;
    call->task(call->argument);
    free(call);
    pthread_mutex_lock(&server->mutex);
    --work->host_tasks;
    wake_reactor(server);
    pthread_mutex_unlock(&server->mutex);
}

bare_status bare_request_dispatch_host(bare_request *request, bare_host_task task, void *argument)
{
    bare_server *server = request->server;
    if (!server || !server->options.dispatch_to_host || !task) {
        return BARE_INVALID;
    }
    host_call *call = malloc(sizeof(*call));
    if (!call) {
        return BARE_INTERNAL;
    }
    request_work *work = (request_work *)request;
    *call = (host_call){work, task, argument};
    pthread_mutex_lock(&server->mutex);
    if (server->stopping || work->host_tasks >= 16 || bare_request_cancelled(request)) {
        pthread_mutex_unlock(&server->mutex);
        free(call);
        return BARE_BUSY;
    }
    ++work->host_tasks;
    pthread_mutex_unlock(&server->mutex);
    bare_status status = server->options.dispatch_to_host(server->options.host_context,
                                                          run_host_task, call);
    if (status != BARE_OK) {
        free(call);
        pthread_mutex_lock(&server->mutex);
        --work->host_tasks;
        pthread_mutex_unlock(&server->mutex);
    }
    return status;
}

static void close_watch(request_work *work)
{
    if (work->peer_closed) {
        event_free(work->peer_closed);
        work->peer_closed = NULL;
    }
}

static void forget_peer(network_peer *peer)
{
    bare_server *server = peer->server;
    network_peer **link = &server->peers;
    while (*link != peer) link = &(*link)->next;
    *link = peer->next;
    pthread_mutex_lock(&server->mutex);
    --server->metrics.connections;
    pthread_mutex_unlock(&server->mutex);
    bare_spool_discard(peer->upload);
    free(peer);
}

static void connection_closed(struct evhttp_connection *connection, void *argument)
{
    (void)connection;
    network_peer *peer = argument;
    if (peer->work) {
        request_work *work = peer->work;
        close_watch(work);
        work->orphan = work->http;
        work->http = NULL;
        work->peer = NULL;
        atomic_store(&work->request.cancelled, true);
    }
    forget_peer(peer);
}

static int accept_connection(struct evhttp_connection *connection, void *argument)
{
    bare_server *server = argument;
    pthread_mutex_lock(&server->mutex);
    if (server->stopping || server->metrics.connections >= server->options.max_connections) {
        ++server->metrics.connection_rejects;
        pthread_mutex_unlock(&server->mutex);
        return -1;
    }
    network_peer *peer = calloc(1, sizeof(*peer));
    if (!peer) {
        ++server->metrics.connection_rejects;
        pthread_mutex_unlock(&server->mutex);
        return -1;
    }
    *peer = (network_peer){.server = server, .connection = connection,
                          .next = server->peers, .accepted = bare_now_ms()};
    server->peers = peer;
    ++server->metrics.connections;
    pthread_mutex_unlock(&server->mutex);
    evhttp_connection_set_closecb(connection, connection_closed, peer);
    return 0;
}

static void reply_complete(struct evhttp_request *http, void *argument)
{
    (void)http;
    request_work *work = argument;
    close_watch(work);
    work->peer->work = NULL;
    work->peer = NULL;
    work->http = NULL;
}

static void peer_closed(evutil_socket_t fd, short events, void *argument)
{
    (void)fd;
    (void)events;
    request_work *work = argument;
    if (work->http) {
        evhttp_connection_free(evhttp_request_get_connection(work->http));
    }
}

static void simple_reply(struct evhttp_request *req, int code)
{
    struct evkeyvalq *headers = evhttp_request_get_output_headers(req);
    evhttp_add_header(headers, "Connection", "close");
    evhttp_add_header(headers, "Cache-Control", "no-store");
    evhttp_add_header(headers, "Content-Type", "application/json");
    if (code == 503) {
        evhttp_add_header(headers, "Retry-After", "1");
    }
    struct evbuffer *body = evbuffer_new();
    if (body && evhttp_request_get_command(req) != EVHTTP_REQ_HEAD) {
        evbuffer_add_printf(body, "{\"error\":{\"status\":%d}}\n", code);
    }
    evhttp_send_reply(req, code, NULL, body);
    if (body) {
        evbuffer_free(body);
    }
}

static bare_method request_method(enum evhttp_cmd_type type)
{
    switch (type) {
    case EVHTTP_REQ_GET: return BARE_GET;
    case EVHTTP_REQ_POST: return BARE_POST;
    case EVHTTP_REQ_PUT: return BARE_PUT;
    case EVHTTP_REQ_PATCH: return BARE_PATCH;
    case EVHTTP_REQ_DELETE: return BARE_DELETE;
    case EVHTTP_REQ_HEAD: return BARE_HEAD;
    case EVHTTP_REQ_OPTIONS: return BARE_OPTIONS;
    default: return 0;
    }
}

static network_peer *server_peer(bare_server *server, struct evhttp_connection *connection)
{
    network_peer *peer = server->peers;
    while (peer && peer->connection != connection) peer = peer->next;
    return peer;
}

static void upload_chunk(struct evhttp_request *http, void *argument)
{
    bare_server *server = evhttp_get_request_policy_arg(argument);
    struct evhttp_connection *connection = evhttp_request_get_connection(http);
    network_peer *peer = server_peer(server, connection);
    if (!peer || !peer->upload) return;
    struct evbuffer *body = evhttp_request_get_input_buffer(http);
    size_t length = evbuffer_get_length(body);
    char bytes[BARE_SPOOL_CHUNK];
    if (length > sizeof(bytes) || evbuffer_copyout(body, bytes, length) != (ev_ssize_t)length ||
        bare_spool_submit(peer->upload, bytes, length) != BARE_OK) {
        /* Wait for the callback to return before releasing the HTTP request. */
        peer->upload_size = 0;
    }
    bufferevent_disable(evhttp_connection_get_bufferevent(connection), EV_READ);
    peer->paused = true;
}

static bool parse_ip(const char *text, size_t length, ip_address *out)
{
    char copy[INET6_ADDRSTRLEN];
    if (!text || !length || length >= sizeof(copy)) return false;
    memcpy(copy, text, length);
    copy[length] = '\0';
    *out = (ip_address){.family = AF_INET};
    if (inet_pton(AF_INET, copy, out->bytes) == 1) return true;
    out->family = AF_INET6;
    if (inet_pton(AF_INET6, copy, out->bytes) != 1) return false;
    static const unsigned char mapped[12] = {[10] = 0xff, [11] = 0xff};
    if (!memcmp(out->bytes, mapped, sizeof(mapped))) {
        *out = (ip_address){.family = AF_INET, .bytes = {out->bytes[12], out->bytes[13], out->bytes[14], out->bytes[15]}};
    }
    return true;
}

static bool trusted_proxy(const bare_server *server, const char *text, size_t length, bool *valid)
{
    ip_address address;
    *valid = parse_ip(text, length, &address);
    for (size_t i = 0; *valid && i < server->proxy_count; ++i) {
        if (server->proxies[i].family == address.family &&
            !memcmp(server->proxies[i].bytes, address.bytes, sizeof(address.bytes))) return true;
    }
    return false;
}

/* Walk X-Forwarded-For from the right while hops belong to trusted proxies. */
static bare_str client_address(const bare_server *server, const bare_request *request)
{
    bool valid;
    if (!trusted_proxy(server, request->peer.data, request->peer.len, &valid)) return request->peer;
    bare_str hops = bare_request_header(request, "X-Forwarded-For");
    const char *end = hops.data ? hops.data + hops.len : NULL;
    while (end && end > hops.data) {
        const char *start = end;
        while (start > hops.data && start[-1] != ',') --start;
        const char *first = start, *last = end;
        while (first < last && (*first == ' ' || *first == '\t')) ++first;
        while (last > first && (last[-1] == ' ' || last[-1] == '\t')) --last;
        bool trusted = trusted_proxy(server, first, (size_t)(last - first), &valid);
        if (!valid) break;
        if (!trusted) return (bare_str){first, (size_t)(last - first)};
        end = start > hops.data ? start - 1 : start;
    }
    return request->peer;
}

static int request_policy(struct evhttp_request *http, void *argument)
{
    bare_server *server = argument;
    const char *target = evhttp_request_get_uri(http);
    const bare_route *route = bare_find_route(server->app, request_method(evhttp_request_get_command(http)), target);
    if (!route || !route->spool_body) return 0;
    size_t limit = server->options.upload_bytes;
    if (route->spool_max_bytes && route->spool_max_bytes < limit) limit = route->spool_max_bytes;
    struct evhttp_connection *connection = evhttp_request_get_connection(http);
    network_peer *peer = server_peer(server, connection);
    if (!peer || !server->accept_uploads) return 503;
    const struct evkeyvalq *headers = evhttp_request_get_input_headers(http);
    const char *host = evhttp_find_header(headers, "Host");
    const char *origin = evhttp_find_header(headers, "Origin");
    const char *cookie = evhttp_find_header(headers, "Cookie");
    if (!host || strcmp(host, server->host)) return 400;
    bool machine = route->machine && !origin && !cookie;
    if (!machine && (cookie || server->options.exposure == BARE_LOOPBACK_ONLY || origin) &&
        (!origin || strcmp(origin, server->origin))) return 403;
    const char *length = evhttp_find_header(headers, "Content-Length");
    if (!length || evhttp_find_header(headers, "Transfer-Encoding")) return 411;
    if (!*length || strspn(length, "0123456789") != strlen(length)) return 400;
    errno = 0;
    unsigned long long bytes = strtoull(length, NULL, 10);
    if (errno || bytes > limit) return 413;
    if (!bytes) return 422;
    peer->upload = bare_spool_create(server->uploads);
    if (!peer->upload) return 503;
    peer->upload_size = (size_t)bytes;
    evhttp_request_set_body_limit(http, limit);
    evhttp_request_set_chunked_cb(http, upload_chunk);
    bufferevent_setwatermark(evhttp_connection_get_bufferevent(connection), EV_READ, 0, BARE_SPOOL_CHUNK);
    return 0;
}

static int copy_request(request_work *work, struct evhttp_request *http)
{
    bare_request *request = &work->request;
    bare_server *server = work->server;
    if (!request->method) {
        return 405;
    }
    if (!bare_request_target(request, evhttp_request_get_uri(http))) {
        return 400;
    }
    struct evkeyval *header;
    for (header = evhttp_request_get_input_headers(http)->tqh_first; header;
         header = header->next.tqe_next) {
        if (!bare_add_request_header(request, header->key, header->value)) {
            return 400;
        }
    }
    bare_str host = bare_request_header(request, "Host");
    bare_str origin = bare_request_header(request, "Origin");
    if (!host.data || strcmp(host.data, server->host)) {
        return 400;
    }
    bare_str cookie = bare_request_header(request, "Cookie");
    bare_str content_type = bare_request_header(request, "Content-Type");
    bool form = content_type.data && (!strncasecmp(content_type.data, "application/x-www-form-urlencoded", 33) ||
                                     !strncasecmp(content_type.data, "multipart/form-data", 19));
    if (request->method != BARE_GET && request->method != BARE_HEAD && request->method != BARE_OPTIONS &&
        (!origin.data || strcmp(origin.data, server->origin))) {
        const bare_route *route = origin.data || cookie.data ? NULL :
            bare_find_route(server->app, request->method, request->path.data);
        bool machine = route && route->machine;
        if (!machine && (server->options.exposure == BARE_LOOPBACK_ONLY || cookie.data || form)) return 403;
        request->cross_origin_write = origin.data != NULL;
    }
    char *peer_address = NULL;
    ev_uint16_t peer_port;
    evhttp_connection_get_peer(evhttp_request_get_connection(http), &peer_address, &peer_port);
    if (peer_address) {
        size_t length = strlen(peer_address);
        char *copy = bare_copy(request, (bare_str){peer_address, length});
        if (!copy) return 500;
        request->peer = (bare_str){copy, length};
        if (server->proxy_count) request->client = client_address(server, request);
    }
    if (work->peer->upload) return work->peer->upload_size ? 0 : 507;
    struct evbuffer *input = evhttp_request_get_input_buffer(http);
    size_t len = evbuffer_get_length(input);
    if (len > server->options.max_body) {
        return 413;
    }
    char *body = bare_request_alloc(request, len + 1);
    if (!body || evbuffer_copyout(input, body, len) != (ev_ssize_t)len) {
        return 500;
    }
    request->body = (bare_str){body, len};
    return 0;
}

static void queue_work(bare_server *server, request_work *work)
{
    work->queued_at = bare_now_ms();
    if (server->tail) server->tail->queued_next = work;
    else server->head = work;
    server->tail = work;
    ++server->metrics.queued;
    pthread_cond_signal(&server->changed);
}

static void receive_request(struct evhttp_request *http, void *argument)
{
    bare_server *server = argument;
    struct evhttp_connection *connection = evhttp_request_get_connection(http);
    network_peer *peer = server_peer(server, connection);
    if (!peer) {
        simple_reply(http, 500);
        return;
    }
    peer->complete_request = true;
    pthread_mutex_lock(&server->mutex);
    bool reject = server->stopping || server->metrics.queued >= server->options.queue_depth ||
                  server->inflight_count >= server->options.max_inflight;
    if (reject) {
        ++server->metrics.rejected;
    }
    pthread_mutex_unlock(&server->mutex);
    if (reject) {
        simple_reply(http, 503);
        return;
    }
    request_work *work = calloc(1, sizeof(*work));
    if (!work) {
        simple_reply(http, 503);
        return;
    }
    bare_request_init(&work->request, server->app, request_method(evhttp_request_get_command(http)),
                      server->options.max_response);
    work->server = server;
    work->peer = peer;
    work->request.server = server;
    work->accepted = peer->accepted;
    work->received = bare_now_ms();
    work->request.deadline = work->received + server->options.handler_ms;
    int error = copy_request(work, http);
    if (error) {
        bare_request_clear(&work->request);
        free(work);
        simple_reply(http, error);
        return;
    }

    pthread_mutex_lock(&server->mutex);
    if (server->stopping) {
        ++server->metrics.rejected;
        pthread_mutex_unlock(&server->mutex);
        bare_request_clear(&work->request);
        free(work);
        simple_reply(http, 503);
        return;
    }
    work->http = http;
    peer->work = work;
    work->request.spool = peer->upload;
    work->request.upload_size = peer->upload_size;
    work->waiting_spool = peer->upload != NULL;
    peer->upload = NULL;
    evhttp_request_own(http);
    evhttp_request_set_on_complete_cb(http, reply_complete, work);
    if (event_base_get_features(server->base) & EV_FEATURE_EARLY_CLOSE) {
        int fd = bufferevent_getfd(evhttp_connection_get_bufferevent(connection));
        work->peer_closed = event_new(server->base, fd, EV_CLOSED, peer_closed, work);
        if (work->peer_closed && event_add(work->peer_closed, NULL)) {
            close_watch(work);
        }
    }
    work->next = server->inflight;
    server->inflight = work;
    ++server->inflight_count;
    work->request.id = ++server->metrics.admitted;
    if (!work->waiting_spool) queue_work(server, work);
    pthread_mutex_unlock(&server->mutex);
}

static void upgrade_websocket(request_work *work)
{
    bare_server *server = work->server;
    pthread_mutex_lock(&server->mutex);
    bool full = server->metrics.websockets >= server->options.max_websockets;
    if (full) ++server->metrics.rejected;
    pthread_mutex_unlock(&server->mutex);
    int error = full ? 503 : bare_ws_upgrade(&work->request, work->http, server->origin,
                                             server->topics, &work->websocket);
    if (error) {
        work->response_code = error;
        simple_reply(work->http, error);
        return;
    }
    work->response_code = 101;
    close_watch(work);
    work->http = NULL;
    work->peer->connection = NULL;
    pthread_mutex_lock(&server->mutex);
    ++server->metrics.websockets;
    pthread_mutex_unlock(&server->mutex);
}

static void send_response(request_work *work, uint64_t now, bool expired)
{
    bare_server *server = work->server;
    struct evhttp_request *http = work->http;
    work->sending = now;
    work->response_code = expired ? 504 : 500;
    if (expired) {
        simple_reply(http, 504);
        return;
    }
    bare_response *response = work->request.response;
    if (!response) {
        simple_reply(http, 500);
        return;
    }
    if (response->websocket) {
        upgrade_websocket(work);
        return;
    }

    work->response_code = response->code;
    struct evkeyvalq *headers = evhttp_request_get_output_headers(http);
    char id[32];
    snprintf(id, sizeof(id), "%llu", (unsigned long long)work->request.id);
    evhttp_add_header(headers, "Content-Type", response->content_type);
    evhttp_add_header(headers, "Connection", "close");
    evhttp_add_header(headers, "X-Request-Id", id);
    evhttp_add_header(headers, "X-Content-Type-Options", "nosniff");
    bool has_cache_control = false;
    for (size_t i = 0; i < response->header_count; ++i) {
        const bare_header *header = &response->headers[i];
        if (!strcasecmp(header->name, "Cache-Control")) {
            has_cache_control = true;
        }
        evhttp_add_header(headers, header->name, header->value);
    }
    if (response->private_revalidate) {
        evhttp_add_header(headers, "Cache-Control", "private, no-cache");
        evhttp_add_header(headers, "Vary", "Cookie, Authorization");
    } else if (!has_cache_control) {
        evhttp_add_header(headers, "Cache-Control", "private, no-store");
    }

    if (response->file) {
        char length[32];
        snprintf(length, sizeof(length), "%zu", response->file->length);
        evhttp_add_header(headers, "Content-Length", length);
    }
    if (work->request.method == BARE_HEAD || (response->file && !response->file->length)) {
        if (!response->next && !response->file && response->code != 204 && response->code != 304) {
            char length[32];
            snprintf(length, sizeof(length), "%zu", response->body.len);
            evhttp_add_header(headers, "Content-Length", length);
        }
        evhttp_send_reply(http, response->code, NULL, NULL);
        return;
    }
    if (response->next || response->file) {
        pthread_mutex_lock(&server->mutex);
        bool full = server->metrics.streams >= server->options.max_streams;
        if (!full) {
            ++server->metrics.streams;
            work->streaming = true;
        } else {
            ++server->metrics.rejected;
        }
        pthread_mutex_unlock(&server->mutex);
        if (full) {
            work->response_code = 503;
            evhttp_clear_headers(headers);
            simple_reply(http, 503);
            return;
        }
        if (response->file) {
            work->download = server->uploads ? bare_spool_create(server->uploads) : NULL;
            if (!work->download) {
                work->response_code = 503;
                evhttp_clear_headers(headers);
                simple_reply(http, 503);
                return;
            }
            bare_spool_adopt_download(work->download, response->file->fd);
            response->file->fd = -1;
            work->file_offset = response->file->offset;
            work->file_remaining = response->file->length;
        }
        work->next_tick = now;
        evhttp_send_reply_start(http, response->code, NULL);
        return;
    }

    struct evbuffer *body = evbuffer_new();
    int added = -1;
    if (body)
        added = response->body_borrowed && response->body.len
            ? evbuffer_add_reference(body, response->body.data, response->body.len, NULL, NULL)
            : evbuffer_add(body, response->body.data, response->body.len);
    if (added) {
        if (body) {
            evbuffer_free(body);
        }
        work->response_code = 500;
        evhttp_clear_headers(headers);
        simple_reply(http, 500);
        return;
    }
    evhttp_send_reply(http, response->code, NULL, body);
    evbuffer_free(body);
}

static void file_tick(request_work *work)
{
    struct evhttp_connection *peer = evhttp_request_get_connection(work->http);
    struct bufferevent *transport = evhttp_connection_get_bufferevent(peer);
    if (evbuffer_get_length(bufferevent_get_output(transport)) > BARE_SPOOL_CHUNK) return;
    char bytes[BARE_SPOOL_CHUNK];
    size_t count;
    bare_status status = bare_spool_copy_read(work->download, bytes, sizeof(bytes), &count);
    if (status == BARE_BUSY) return;
    if (status != BARE_OK || count > work->file_remaining) {
        evhttp_connection_free(peer);
        return;
    }
    if (count) {
        struct evbuffer *chunk = evbuffer_new();
        if (!chunk || evbuffer_add(chunk, bytes, count)) {
            if (chunk) evbuffer_free(chunk);
            evhttp_connection_free(peer);
            return;
        }
        work->file_offset += count;
        work->file_remaining -= count;
        evhttp_send_reply_chunk(work->http, chunk);
        evbuffer_free(chunk);
    }
    if (!work->file_remaining) {
        work->ending = true;
        evhttp_send_reply_end(work->http);
        return;
    }
    size_t remaining = work->file_remaining;
    if (remaining > sizeof(bytes)) remaining = sizeof(bytes);
    if (bare_spool_queue_read(work->download, work->file_offset, remaining) != BARE_OK)
        evhttp_connection_free(peer);
}

static void stream_tick(request_work *work, uint64_t now)
{
    bare_response *response = work->request.response;
    struct bufferevent *bev = evhttp_connection_get_bufferevent(
        evhttp_request_get_connection(work->http));
    if (evbuffer_get_length(bufferevent_get_output(bev))) {
        return;
    }
    work->next_tick = now + response->tick_ms;
    char bytes[4096];
    bare_stream_buffer buffer = {.data = bytes, .capacity = sizeof(bytes)};
    bare_stream_result result = response->next(response->stream_context, &buffer);
    if (result == BARE_STREAM_WAIT) {
        return;
    }
    if (result != BARE_STREAM_CHUNK || buffer.len > sizeof(bytes)) {
        work->ending = true;
        evhttp_send_reply_end(work->http);
        return;
    }
    struct evbuffer *chunk = evbuffer_new();
    if (!chunk || evbuffer_add(chunk, bytes, buffer.len)) {
        if (chunk) {
            evbuffer_free(chunk);
        }
        work->ending = true;
        evhttp_send_reply_end(work->http);
        return;
    }
    evhttp_send_reply_chunk(work->http, chunk);
    evbuffer_free(chunk);
}

bare_logger *bare_request_logger(const bare_request *request)
{
    return request && request->server ? request->server->options.logger : NULL;
}

bare_status bare_request_log(const bare_request *request, const bare_log_event *event)
{
    if (!request || !event) return BARE_INVALID;
    bare_log_event record = *event;
    record.request_id = request->id;
    record.trace = bare_request_trace(request);
    return bare_log_write(bare_request_logger(request), &record);
}

static void log_request(bare_logger *logger, const bare_trace *trace, bare_trace_context context, uint64_t duration)
{
    const char *method = bare_method_name(trace->method);
    bool slow = duration >= 250;
    const bare_log_field fields[] = {bare_log_text("method", (bare_str){method, strlen(method)}),
        bare_log_text("route", (bare_str){trace->route, strlen(trace->route)}),
        bare_log_int("status", trace->status), bare_log_bool("cancelled", trace->cancelled),
        bare_log_bool("slow", slow), bare_log_uint("duration_ms", duration),
        bare_log_uint("receive_ms", trace->receive_ms), bare_log_uint("queue_ms", trace->queue_ms),
        bare_log_uint("handler_ms", trace->handler_ms), bare_log_uint("send_ms", trace->send_ms)};
    bare_log_level level = trace->status >= 500 ? BARE_LOG_ERROR : slow || trace->cancelled ? BARE_LOG_WARN : BARE_LOG_INFO;
    bare_log_write(logger, &(bare_log_event){.name = "http.request.completed", .level = level,
        .fields = fields, .field_count = sizeof(fields) / sizeof(*fields), .trace = context, .request_id = trace->id});
}

static void free_work(request_work *work, uint64_t now)
{
    bare_server *server = work->server;
    bare_request *request = &work->request;
    if (request->response && request->response->close) {
        request->response->close(request->response->stream_context);
    }
    bool cancelled = bare_request_cancelled(request) &&
                     (atomic_load(&request->cancelled) || work->finished >= request->deadline);
    uint64_t queued_at = work->queued_at ? work->queued_at : work->received;
    uint64_t duration = now - work->accepted;
    bare_trace trace = {.id = request->id, .method = request->method, .status = work->response_code,
        .receive_ms = queued_at - work->accepted, .queue_ms = work->started - queued_at,
        .handler_ms = work->finished - work->started, .send_ms = work->sending ? now - work->sending : 0,
        .cancelled = cancelled};
    if ((server->traces || request->span || server->options.log_requests) && request->route)
        snprintf(trace.route, sizeof(trace.route), "%s", request->route->path);
    bare_trace_context log_context = bare_request_trace(request);
    if (request->span) {
        bare_span *span = request->span;
        span->record.method = trace.method;
        span->record.http_status = trace.status;
        span->record.receive_ms = trace.receive_ms;
        span->record.queue_ms = trace.queue_ms;
        span->record.handler_ms = trace.handler_ms;
        span->record.send_ms = trace.send_ms;
        span->record.cancelled = cancelled;
        if (trace.route[0]) {
            memcpy(span->record.route, trace.route, sizeof(trace.route));
            snprintf(span->record.name, sizeof(span->record.name), "%s %s",
                     bare_method_name(trace.method), trace.route);
        }
        memcpy(trace.trace_id, span->record.context.traceparent + 3, 32);
        uint64_t pre_worker = (trace.receive_ms + trace.queue_ms) * UINT64_C(1000000);
        if (span->record.start_unix_ns > pre_worker && span->monotonic_start > pre_worker) {
            span->record.start_unix_ns -= pre_worker;
            span->monotonic_start -= pre_worker;
        }
        bare_span_end(server->options.tracer, span, cancelled || trace.status >= 500 || trace.status == 0);
    }
    pthread_mutex_lock(&server->mutex);
    ++server->metrics.completed;
    if (cancelled) {
        ++server->metrics.cancelled;
    }
    if (work->streaming) {
        --server->metrics.streams;
    }
    if (server->latency && !request->metrics_scrape && trace.status >= 100 && trace.status < 600) {
        ++server->latency->responses[trace.status / 100 - 1];
        if (!cancelled && !work->streaming && work->queued_at && trace.status >= 200) {
            const uint64_t durations[] = {duration, trace.receive_ms, trace.queue_ms, trace.handler_ms, trace.send_ms};
            bare_latency_observe(server->latency, durations);
        }
    }
    if (server->traces) {
        server->traces[server->trace_next] = trace;
        server->trace_next = (server->trace_next + 1) % server->options.trace_capacity;
        if (server->trace_count < server->options.trace_capacity) ++server->trace_count;
    }
    pthread_mutex_unlock(&server->mutex);
    if (server->options.log_requests && !request->metrics_scrape)
        log_request(server->options.logger, &trace, log_context, duration);
    bare_request_clear(request);
    bare_spool_discard(request->spool);
    bare_spool_discard(work->download);
    free(work);
}

static void resume_upload(network_peer *peer)
{
    if (!peer->upload || !peer->paused) return;
    bare_status status = bare_spool_ready(peer->upload);
    if (status == BARE_BUSY) return;
    if (status != BARE_OK || !peer->upload_size) {
        evhttp_connection_free(peer->connection);
        return;
    }
    peer->paused = false;
    struct bufferevent *transport = evhttp_connection_get_bufferevent(peer->connection);
    bufferevent_enable(transport, EV_READ);
    if (evbuffer_get_length(bufferevent_get_input(transport)))
        bufferevent_trigger(transport, EV_READ, BEV_TRIG_DEFER_CALLBACKS);
}

static void finish_spool(request_work *work, uint64_t now, bool stopping)
{
    bare_status status = bare_spool_ready(work->request.spool);
    if (status == BARE_BUSY && work->http && !stopping && now < work->request.deadline) return;
    bare_server *server = work->server;
    work->waiting_spool = false;
    pthread_mutex_lock(&server->mutex);
    bool full = server->metrics.queued >= server->options.queue_depth;
    if (work->http && !stopping && !server->stopping && now < work->request.deadline && !full && status == BARE_OK) {
        queue_work(server, work);
        pthread_mutex_unlock(&server->mutex);
        return;
    }
    if (full) ++server->metrics.rejected;
    work->started = work->finished = now;
    work->done = true;
    pthread_mutex_unlock(&server->mutex);
    if (work->http && !stopping) {
        work->response_code = now >= work->request.deadline ? 504 : status == BARE_IO ? 507 : 503;
        work->sending = now;
        simple_reply(work->http, work->response_code);
    }
}

bare_status bare_server_publish(bare_server *server, bare_str topic, bare_ws_message_type type, bare_str payload)
{
    bare_status status = server ? bare_ws_check_publish(topic, type, payload) : BARE_INVALID;
    if (status != BARE_OK) return status;
    size_t size = topic.len + payload.len;
    published *message = malloc(sizeof(*message) + size);
    if (!message) return BARE_INTERNAL;
    *message = (published){.type = type, .topic_length = topic.len, .payload_length = payload.len};
    memcpy(message->bytes, topic.data, topic.len);
    if (payload.len) memcpy(message->bytes + topic.len, payload.data, payload.len);
    pthread_mutex_lock(&server->mutex);
    publish_queue *queue = &server->publishing;
    if (server->stopping) status = BARE_CANCELLED;
    else if (queue->count >= server->options.publish_queue ||
             size > server->options.publish_bytes - queue->bytes) {
        status = BARE_BUSY;
        ++server->metrics.publish_rejects;
    } else {
        if (queue->tail) queue->tail->next = message;
        else {
            queue->head = message;
            wake_reactor(server);
        }
        queue->tail = message;
        ++queue->count;
        queue->bytes += size;
        ++server->metrics.published;
    }
    pthread_mutex_unlock(&server->mutex);
    if (status != BARE_OK) free(message);
    return status;
}

bare_status bare_request_publish(const bare_request *request, bare_str topic, bare_ws_message_type type,
                                 bare_str payload)
{
    if (!request) return BARE_INVALID;
    return request->server ? bare_server_publish(request->server, topic, type, payload)
                           : bare_ws_check_publish(topic, type, payload);
}

/* Delivers before the socket ticks flush, or frees the messages once stopping. */
static void drain_published(bare_server *server, published *message, bool stopping)
{
    while (message) {
        published *next = message->next;
        if (!stopping)
            bare_ws_deliver(server->topics, (bare_str){message->bytes, message->topic_length}, message->type,
                            (bare_str){message->bytes + message->topic_length, message->payload_length});
        free(message);
        message = next;
    }
}

static void reactor_tick(evutil_socket_t fd, short events, void *argument)
{
    (void)events;
    bare_server *server = argument;
    if (fd >= 0) {
        char bytes[1024];
        while (read(fd, bytes, sizeof(bytes)) > 0) {}
    }
    pthread_mutex_lock(&server->mutex);
    bool stopping = server->stopping;
    published *messages = server->publishing.head;
    server->publishing = (publish_queue){0};
    pthread_mutex_unlock(&server->mutex);
    drain_published(server, messages, stopping);
    if (stopping && server->listener) {
        evhttp_del_accept_socket(server->http, server->listener);
        server->listener = NULL;
    }
    uint64_t now = bare_now_ms();
    network_peer *peer = server->peers;
    while (peer) {
        network_peer *next = peer->next;
        if (!peer->work && (stopping || (!peer->complete_request &&
            now - peer->accepted >= server->options.receive_ms))) {
            evhttp_connection_free(peer->connection);
        } else if (!peer->work && !peer->complete_request) resume_upload(peer);
        peer = next;
    }
    request_work **cursor = &server->inflight;
    while (*cursor) {
        request_work *work = *cursor;
        if (work->waiting_spool) finish_spool(work, now, stopping);
        pthread_mutex_lock(&server->mutex);
        bool done = work->done;
        bool host_pending = work->host_tasks != 0;
        pthread_mutex_unlock(&server->mutex);
        bool expired = !work->sending && now >= work->request.deadline;
        if (work->websocket) {
            if (!bare_ws_tick(work->websocket, now, server->options.websocket_idle_ms, stopping)) {
                bare_ws_destroy(work->websocket);
                work->websocket = NULL;
                forget_peer(work->peer);
                work->peer = NULL;
                pthread_mutex_lock(&server->mutex);
                --server->metrics.websockets;
                pthread_mutex_unlock(&server->mutex);
            }
        } else if (stopping || (work->http && work->sending &&
                        now - work->sending >= (work->streaming ? server->options.stream_ms
                                                                : server->options.send_ms))) {
            atomic_store(&work->request.cancelled, true);
            if (work->http) {
                evhttp_connection_free(evhttp_request_get_connection(work->http));
            }
        } else if (work->http && !work->sending && (done || expired)) {
            send_response(work, now, expired && (!done || work->finished >= work->request.deadline));
        } else if (work->http && work->streaming && !work->ending && now >= work->next_tick) {
            if (work->download) file_tick(work);
            else stream_tick(work, now);
        }
        if (work->orphan) {
            evhttp_request_free(work->orphan);
            work->orphan = NULL;
        }
        if (done && !host_pending && !work->http && !work->websocket) {
            *cursor = work->next;
            --server->inflight_count;
            free_work(work, now);
        } else {
            cursor = &work->next;
        }
    }
    if (stopping && !server->inflight && bare_spool_pool_idle(server->uploads)) {
        event_base_loopbreak(server->base);
    }
}

static void *reactor_main(void *argument)
{
    bare_server *server = argument;
    while (event_base_dispatch(server->base) < 0) {
        pthread_mutex_lock(&server->mutex);
        server->stopping = true;
        pthread_cond_broadcast(&server->changed);
        pthread_mutex_unlock(&server->mutex);
        reactor_tick(-1, 0, server);
        if (!server->inflight) {
            break;
        }
        struct timespec delay = {.tv_nsec = 10000000};
        nanosleep(&delay, NULL);
    }
    pthread_mutex_lock(&server->mutex);
    server->finished = true;
    pthread_cond_broadcast(&server->changed);
    pthread_mutex_unlock(&server->mutex);
    return NULL;
}

static void release_server(bare_server *server)
{
    drain_published(server, server->publishing.head, true);
    bare_ws_topics_free(server->topics);
    if (server->wake_event) event_free(server->wake_event);
    if (server->timer) event_free(server->timer);
    if (server->http) evhttp_free(server->http);
    bare_spool_pool_close(server->uploads);
#ifdef BARE_ENABLE_TLS
    SSL_CTX_free(server->tls);
#endif
    if (server->base) event_base_free(server->base);
    if (server->wake[0] >= 0) close(server->wake[0]);
    if (server->wake[1] >= 0) close(server->wake[1]);
    free(server->workers);
    free(server->traces);
    free(server->latency);
    if (server->own_logger) bare_logger_close(server->own_logger, UINT_MAX);
    pthread_cond_destroy(&server->changed);
    pthread_mutex_destroy(&server->mutex);
    free(server);
}

static bare_status configure(bare_server *server, const bare_server_options *options,
                             struct sockaddr_in *address)
{
    if (options) {
        server->options = *options;
    }
    bare_server_options *o = &server->options;
    if (!o->workers) o->workers = 4;
    if (!o->queue_depth) o->queue_depth = 32;
    if (!o->max_inflight) o->max_inflight = 64;
    if (!o->max_connections) o->max_connections = 128;
    if (!o->max_streams) o->max_streams = 16;
    if (!o->max_websockets) o->max_websockets = 32;
    if (!o->timeout_ms) o->timeout_ms = 5000;
    if (!o->receive_ms) o->receive_ms = 10000;
    if (!o->handler_ms) o->handler_ms = 5000;
    if (!o->send_ms) o->send_ms = 5000;
    if (!o->stream_ms) o->stream_ms = 60000;
    if (!o->websocket_idle_ms) o->websocket_idle_ms = 120000;
    if (!o->max_body) o->max_body = 64 * 1024;
    if (!o->max_headers) o->max_headers = 16 * 1024;
    if (!o->max_response) o->max_response = 1024 * 1024;
    if (!o->upload_bytes) o->upload_bytes = 8 * 1024 * 1024;
    if (!o->upload_slots) o->upload_slots = 4;
    if (!o->publish_queue) o->publish_queue = 256;
    if (!o->publish_bytes) o->publish_bytes = 1024 * 1024;

    if (o->workers > 128 || o->queue_depth > 4096 || o->max_inflight > 4096 || o->max_connections > 4096 ||
        o->max_websockets > 4096 || o->trace_capacity > 512 ||
        o->upload_slots > 32 || o->upload_bytes > 64 * 1024 * 1024 ||
        o->publish_queue > 4096 || o->publish_bytes > 64 * 1024 * 1024 ||
        o->max_body > 1024 * 1024 || o->max_headers > 65536 || o->max_response > 1024 * 1024 ||
        o->max_response < 256 || (o->exposure != BARE_LOOPBACK_ONLY && o->exposure != BARE_STANDALONE) ||
        (o->host && (strlen(o->host) >= sizeof(server->host) || !bare_valid_header("Host", o->host))) ||
        (o->origin && (strlen(o->origin) >= sizeof(server->origin) || !bare_valid_header("Origin", o->origin)))) {
        return BARE_INVALID;
    }
    if ((o->tls_certificate == NULL) != (o->tls_private_key == NULL) ||
        (o->tls_certificate && !bare_http_tls_enabled())) return BARE_INVALID;
    for (const char *item = o->trusted_proxies; item && *item; ) {
        const char *end = item + strcspn(item, ",");
        const char *first = item, *last = end;
        while (first < last && *first == ' ') ++first;
        while (last > first && last[-1] == ' ') --last;
        if (server->proxy_count == sizeof(server->proxies) / sizeof(*server->proxies) ||
            !parse_ip(first, (size_t)(last - first), &server->proxies[server->proxy_count++]) ||
            (*end && !end[1])) return BARE_INVALID;
        item = *end ? end + 1 : end;
    }
    o->trusted_proxies = NULL;
    const char *listen = o->listen_address ? o->listen_address : "127.0.0.1:0";
    char ip[INET_ADDRSTRLEN];
    const char *colon = strchr(listen, ':');
    if (!colon || colon == listen || (size_t)(colon - listen) >= sizeof(ip) ||
        !colon[1] || strlen(colon + 1) > 5 || strspn(colon + 1, "0123456789") != strlen(colon + 1)) {
        return BARE_INVALID;
    }
    size_t len = (size_t)(colon - listen);
    memcpy(ip, listen, len);
    ip[len] = '\0';
    unsigned long port = strtoul(colon + 1, NULL, 10);
    *address = (struct sockaddr_in){.sin_family = AF_INET, .sin_port = htons((uint16_t)port)};
    if (port > 65535 || inet_pton(AF_INET, ip, &address->sin_addr) != 1 ||
        (o->exposure == BARE_LOOPBACK_ONLY && (ntohl(address->sin_addr.s_addr) >> 24) != 127)) {
        return BARE_INVALID;
    }
    return BARE_OK;
}

#ifdef BARE_ENABLE_TLS
static struct bufferevent *tls_connection(struct event_base *base, void *argument)
{
    bare_server *server = argument;
    SSL *ssl = SSL_new(server->tls);
    if (!ssl) return NULL;
    struct bufferevent *bev = bufferevent_openssl_socket_new(base, -1, ssl, BUFFEREVENT_SSL_ACCEPTING,
                                                           BEV_OPT_CLOSE_ON_FREE);
    if (!bev) SSL_free(ssl);
    return bev;
}

static bare_status enable_tls(bare_server *server)
{
    server->tls = SSL_CTX_new(TLS_server_method());
    if (!server->tls ||
        !SSL_CTX_set_min_proto_version(server->tls, TLS1_2_VERSION) ||
        SSL_CTX_use_certificate_chain_file(server->tls, server->options.tls_certificate) != 1 ||
        SSL_CTX_use_PrivateKey_file(server->tls, server->options.tls_private_key, SSL_FILETYPE_PEM) != 1 ||
        SSL_CTX_check_private_key(server->tls) != 1) return BARE_IO;
    evhttp_set_bevcb(server->http, tls_connection, server);
    return BARE_OK;
}
#endif

static struct bufferevent *plain_connection(struct event_base *base, void *argument)
{
    (void)argument;
    return bufferevent_socket_new(base, -1, BEV_OPT_CLOSE_ON_FREE);
}

static bare_status setup_http(bare_server *server, const struct sockaddr_in *address)
{
    server->base = event_base_new();
    if (!server->base) return BARE_INTERNAL;
    server->http = evhttp_new(server->base);
    if (!server->http) return BARE_INTERNAL;
    bool tls = server->options.tls_certificate != NULL;
    evhttp_set_bevcb(server->http, plain_connection, server);
#ifdef BARE_ENABLE_TLS
    if (tls) {
        bare_status status = enable_tls(server);
        if (status != BARE_OK) return status;
    }
#endif
    server->options.tls_certificate = NULL;
    server->options.tls_private_key = NULL;
    char ip[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &address->sin_addr, ip, sizeof(ip));
    server->listener = evhttp_bind_socket_with_handle(server->http, ip, ntohs(address->sin_port));
    if (!server->listener) return BARE_IO;
    struct sockaddr_in bound;
    socklen_t len = sizeof(bound);
    if (getsockname(evhttp_bound_socket_get_fd(server->listener), (struct sockaddr *)&bound, &len)) {
        return BARE_IO;
    }
    snprintf(server->address, sizeof(server->address), "%s:%u", ip, (unsigned)ntohs(bound.sin_port));
    snprintf(server->host, sizeof(server->host), "%s",
             server->options.host ? server->options.host : server->address);
    if (server->options.origin) {
        snprintf(server->origin, sizeof(server->origin), "%s", server->options.origin);
    } else {
        snprintf(server->origin, sizeof(server->origin), "%s://%s", tls ? "https" : "http", server->host);
    }
    server->options.listen_address = server->address;
    server->options.host = server->host;
    server->options.origin = server->origin;
    unsigned timeout = server->options.timeout_ms;
    struct timeval inactivity = {.tv_sec = timeout / 1000, .tv_usec = (timeout % 1000) * 1000};
    evhttp_set_timeout_tv(server->http, &inactivity);
    evhttp_set_max_headers_size(server->http, (ev_ssize_t)server->options.max_headers);
    evhttp_set_max_body_size(server->http, (ev_ssize_t)server->options.max_body);
    evhttp_set_allowed_methods(server->http, EVHTTP_REQ_GET | EVHTTP_REQ_POST | EVHTTP_REQ_PUT |
                               EVHTTP_REQ_PATCH | EVHTTP_REQ_DELETE | EVHTTP_REQ_HEAD | EVHTTP_REQ_OPTIONS);
    evhttp_set_gencb(server->http, receive_request, server);
    evhttp_set_new_connection_cb(server->http, accept_connection, server);
    evhttp_set_request_policy(server->http, request_policy, server);
    if (pipe2(server->wake, O_NONBLOCK | O_CLOEXEC)) return BARE_IO;
    server->wake_event = event_new(server->base, server->wake[0], EV_READ | EV_PERSIST,
                                   reactor_tick, server);
    server->timer = event_new(server->base, -1, EV_PERSIST, reactor_tick, server);
    struct timeval tick = {.tv_usec = 10000};
    if (!server->wake_event || !server->timer || event_add(server->wake_event, NULL) ||
        event_add(server->timer, &tick)) {
        return BARE_INTERNAL;
    }
    return BARE_OK;
}

bare_status bare_server_start(const bare_app *app, const bare_server_options *options,
                              bare_server **out)
{
    if (!out) return BARE_INVALID;
    *out = NULL;
    bare_status status = bare_app_check(app);
    if (status != BARE_OK) return status;
    bare_server *server = calloc(1, sizeof(*server));
    if (!server) return BARE_INTERNAL;
    server->wake[0] = server->wake[1] = -1;
    server->app = app;
    if (pthread_mutex_init(&server->mutex, NULL)) {
        free(server);
        return BARE_INTERNAL;
    }
    pthread_condattr_t attr;
    int result = pthread_condattr_init(&attr);
    if (!result) {
        result = pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
        if (!result) result = pthread_cond_init(&server->changed, &attr);
        pthread_condattr_destroy(&attr);
    }
    if (result) {
        pthread_mutex_destroy(&server->mutex);
        free(server);
        return BARE_INTERNAL;
    }

    struct sockaddr_in address;
    status = configure(server, options, &address);
    if (status == BARE_OK && server->options.trace_capacity) {
        server->traces = calloc(server->options.trace_capacity, sizeof(*server->traces));
        if (!server->traces) status = BARE_INTERNAL;
    }
    if (status == BARE_OK && server->options.measure_requests) {
        server->latency = calloc(1, sizeof(*server->latency));
        if (!server->latency) status = BARE_INTERNAL;
    }
    if (status == BARE_OK && !(server->topics = bare_ws_topics_new(server->options.max_websockets)))
        status = BARE_INTERNAL;
    if (status == BARE_OK) status = setup_http(server, &address);
    if (status == BARE_OK && (server->options.file_io || server->options.upload_directory)) {
        server->accept_uploads = server->options.upload_directory != NULL;
        status = bare_spool_pool_open(server->options.upload_directory, server->options.upload_slots,
                                      wake_for_disk, server, &server->uploads);
        server->options.upload_directory = NULL;
    }
    if (status == BARE_OK && server->options.log_requests && !server->options.logger) {
        status = bare_logger_open(NULL, &server->own_logger);
        server->options.logger = server->own_logger;
    }
    if (status != BARE_OK) {
        release_server(server);
        return status;
    }
    server->workers = calloc(server->options.workers, sizeof(*server->workers));
    if (!server->workers) {
        release_server(server);
        return BARE_INTERNAL;
    }
    while (server->workers_started < server->options.workers) {
        if (pthread_create(&server->workers[server->workers_started], NULL, worker_main, server)) {
            break;
        }
        ++server->workers_started;
    }
    if (server->workers_started != server->options.workers ||
        pthread_create(&server->reactor, NULL, reactor_main, server)) {
        pthread_mutex_lock(&server->mutex);
        server->stopping = true;
        pthread_cond_broadcast(&server->changed);
        pthread_mutex_unlock(&server->mutex);
        for (unsigned i = 0; i < server->workers_started; ++i) {
            pthread_join(server->workers[i], NULL);
        }
        release_server(server);
        return BARE_INTERNAL;
    }
    *out = server;
    return BARE_OK;
}

const char *bare_http_version(void) { return event_get_version(); }

bool bare_http_tls_enabled(void)
{
#ifdef BARE_ENABLE_TLS
    return true;
#else
    return false;
#endif
}

const char *bare_server_address(const bare_server *server) { return server->address; }

size_t bare_server_traces(bare_server *server, bare_trace *out, size_t capacity)
{
    if (!server || !out || !capacity) return 0;
    pthread_mutex_lock(&server->mutex);
    size_t count = capacity < server->trace_count ? capacity : server->trace_count;
    size_t index = server->trace_next;
    for (size_t i = 0; i < count; ++i) {
        index = index ? index - 1 : server->options.trace_capacity - 1;
        out[i] = server->traces[index];
    }
    pthread_mutex_unlock(&server->mutex);
    return count;
}

size_t bare_request_traces(const bare_request *request, bare_trace *out, size_t capacity)
{
    return request ? bare_server_traces(request->server, out, capacity) : 0;
}

bare_metrics bare_server_metrics(bare_server *server)
{
    pthread_mutex_lock(&server->mutex);
    bare_metrics metrics = server->metrics;
    pthread_mutex_unlock(&server->mutex);
    return metrics;
}

bare_metrics bare_request_metrics(const bare_request *request)
{
    return request && request->server ? bare_server_metrics(request->server) : (bare_metrics){0};
}

bool bare_http_latency_snapshot(const bare_request *request, bare_http_latency *out)
{
    bare_server *server = request->server;
    if (!server || !server->latency) return false;
    pthread_mutex_lock(&server->mutex);
    *out = *server->latency;
    pthread_mutex_unlock(&server->mutex);
    return true;
}

static bare_status stop_owned_logger(bare_server *server, unsigned wait_ms)
{
    bare_status status = bare_logger_close(server->own_logger, wait_ms);
    if (status == BARE_OK) server->own_logger = NULL;
    return status;
}

bare_status bare_server_stop(bare_server *server, unsigned wait_ms)
{
    if (!server) return BARE_INVALID;
    if (server->joined) return stop_owned_logger(server, wait_ms);
    uint64_t started = bare_now_ms();
    struct timespec deadline;
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    deadline.tv_sec += wait_ms / 1000;
    deadline.tv_nsec += (long)(wait_ms % 1000) * 1000000;
    if (deadline.tv_nsec >= 1000000000) {
        ++deadline.tv_sec;
        deadline.tv_nsec -= 1000000000;
    }
    pthread_mutex_lock(&server->mutex);
    server->stopping = true;
    pthread_cond_broadcast(&server->changed);
    wake_reactor(server);
    while (!server->finished) {
        int status = pthread_cond_timedwait(&server->changed, &server->mutex, &deadline);
        if (status && !server->finished) {
            pthread_mutex_unlock(&server->mutex);
            return status == ETIMEDOUT ? BARE_DEADLINE : BARE_INTERNAL;
        }
    }
    pthread_mutex_unlock(&server->mutex);
    pthread_join(server->reactor, NULL);
    for (unsigned i = 0; i < server->workers_started; ++i) {
        pthread_join(server->workers[i], NULL);
    }
    server->joined = true;
    uint64_t elapsed = bare_now_ms() - started;
    return stop_owned_logger(server, elapsed < wait_ms ? wait_ms - (unsigned)elapsed : 0);
}

bare_status bare_server_destroy(bare_server *server)
{
    if (!server) return BARE_INVALID;
    if (!server->joined || server->own_logger) return BARE_BUSY;
    release_server(server);
    return BARE_OK;
}

int bare_request_temporary_file(const bare_request *request)
{
    return request && request->server ? bare_spool_temporary(request->server->uploads) : -1;
}
