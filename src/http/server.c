#include "internal.h"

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
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

typedef struct network_peer network_peer;

typedef struct request_work {
    bare_request request;
    bare_server *server;
    struct request_work *next, *queued_next;
    struct evhttp_request *http, *orphan;
    struct event *peer_closed;
    uint64_t accepted, received, started, finished, sending, next_tick;
    network_peer *peer;
    unsigned host_tasks;
    int response_code;
    bool done, streaming, ending;
} request_work;

struct network_peer {
    bare_server *server;
    struct evhttp_connection *connection;
    network_peer *next;
    request_work *work;
    uint64_t accepted;
    bool complete_request;
};

struct bare_server {
    const bare_app *app;
    bare_server_options options;
    char address[32], host[256], origin[272];
    struct event_base *base;
    struct evhttp *http;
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
    network_peer *peers;
    request_work *head, *tail, *inflight;
    unsigned inflight_count;
};

static void wake_reactor(bare_server *server)
{
    ssize_t result;
    do {
        result = write(server->wake[1], "", 1);
    } while (result < 0 && errno == EINTR);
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

static void connection_closed(struct evhttp_connection *connection, void *argument)
{
    (void)connection;
    network_peer *peer = argument;
    bare_server *server = peer->server;
    if (peer->work) {
        request_work *work = peer->work;
        close_watch(work);
        work->orphan = work->http;
        work->http = NULL;
        work->peer = NULL;
        atomic_store(&work->request.cancelled, true);
    }
    network_peer **link = &server->peers;
    while (*link != peer) link = &(*link)->next;
    *link = peer->next;
    pthread_mutex_lock(&server->mutex);
    --server->metrics.connections;
    pthread_mutex_unlock(&server->mutex);
    free(peer);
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
        if (server->options.exposure == BARE_LOOPBACK_ONLY || cookie.data || form) return 403;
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
    }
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

static void receive_request(struct evhttp_request *http, void *argument)
{
    bare_server *server = argument;
    struct evhttp_connection *connection = evhttp_request_get_connection(http);
    network_peer *peer = server->peers;
    while (peer && peer->connection != connection) peer = peer->next;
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
    work->peer = peer;
    peer->work = work;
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
    if (server->tail) {
        server->tail->queued_next = work;
    } else {
        server->head = work;
    }
    server->tail = work;
    ++server->metrics.queued;
    pthread_cond_signal(&server->changed);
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
    if (!has_cache_control) {
        evhttp_add_header(headers, "Cache-Control", "private, no-store");
    }

    if (work->request.method == BARE_HEAD) {
        if (!response->next) {
            char length[32];
            snprintf(length, sizeof(length), "%zu", response->body.len);
            evhttp_add_header(headers, "Content-Length", length);
        }
        evhttp_send_reply(http, response->code, NULL, NULL);
        return;
    }
    if (response->next) {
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
        work->next_tick = now;
        evhttp_send_reply_start(http, response->code, NULL);
        return;
    }

    struct evbuffer *body = evbuffer_new();
    if (!body || evbuffer_add(body, response->body.data, response->body.len)) {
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

static void free_work(request_work *work, uint64_t now)
{
    bare_server *server = work->server;
    bare_request *request = &work->request;
    if (request->response && request->response->close) {
        request->response->close(request->response->stream_context);
    }
    bool cancelled = bare_request_cancelled(request) &&
                     (atomic_load(&request->cancelled) || work->finished >= request->deadline);
    pthread_mutex_lock(&server->mutex);
    ++server->metrics.completed;
    if (cancelled) {
        ++server->metrics.cancelled;
    }
    if (work->streaming) {
        --server->metrics.streams;
    }
    pthread_mutex_unlock(&server->mutex);
    if (server->options.log_requests) {
        fprintf(stderr, "{\"request_id\":%llu,\"method\":\"%s\",\"receive_ms\":%llu,\"queue_ms\":%llu,"
                        "\"handler_ms\":%llu,\"send_ms\":%llu,\"status\":%d,\"slow\":%s,\"cancelled\":%s}\n",
                (unsigned long long)request->id, bare_method_name(request->method),
                (unsigned long long)(work->received - work->accepted),
                (unsigned long long)(work->started - work->received),
                (unsigned long long)(work->finished - work->started),
                (unsigned long long)(work->sending ? now - work->sending : 0),
                work->response_code, now - work->accepted >= 250 ? "true" : "false",
                cancelled ? "true" : "false");
    }
    bare_request_clear(request);
    free(work);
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
    pthread_mutex_unlock(&server->mutex);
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
        }
        peer = next;
    }
    request_work **cursor = &server->inflight;
    while (*cursor) {
        request_work *work = *cursor;
        pthread_mutex_lock(&server->mutex);
        bool done = work->done;
        bool host_pending = work->host_tasks != 0;
        pthread_mutex_unlock(&server->mutex);
        bool expired = !work->sending && now >= work->request.deadline;
        if (stopping || (work->http && work->sending &&
                        now - work->sending >= (work->streaming ? server->options.stream_ms
                                                                : server->options.send_ms))) {
            atomic_store(&work->request.cancelled, true);
            if (work->http) {
                evhttp_connection_free(evhttp_request_get_connection(work->http));
            }
        } else if (work->http && !work->sending && (done || expired)) {
            send_response(work, now, expired && (!done || work->finished >= work->request.deadline));
        } else if (work->http && work->streaming && !work->ending && now >= work->next_tick) {
            stream_tick(work, now);
        }
        if (work->orphan) {
            evhttp_request_free(work->orphan);
            work->orphan = NULL;
        }
        if (done && !host_pending && !work->http) {
            *cursor = work->next;
            --server->inflight_count;
            free_work(work, now);
        } else {
            cursor = &work->next;
        }
    }
    if (stopping && !server->inflight) {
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
    if (server->wake_event) event_free(server->wake_event);
    if (server->timer) event_free(server->timer);
    if (server->http) evhttp_free(server->http);
#ifdef BARE_ENABLE_TLS
    SSL_CTX_free(server->tls);
#endif
    if (server->base) event_base_free(server->base);
    if (server->wake[0] >= 0) close(server->wake[0]);
    if (server->wake[1] >= 0) close(server->wake[1]);
    free(server->workers);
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
    if (!o->timeout_ms) o->timeout_ms = 5000;
    if (!o->receive_ms) o->receive_ms = 10000;
    if (!o->handler_ms) o->handler_ms = 5000;
    if (!o->send_ms) o->send_ms = 5000;
    if (!o->stream_ms) o->stream_ms = 60000;
    if (!o->max_body) o->max_body = 64 * 1024;
    if (!o->max_headers) o->max_headers = 16 * 1024;
    if (!o->max_response) o->max_response = 1024 * 1024;

    if (o->workers > 128 || o->queue_depth > 4096 || o->max_inflight > 4096 || o->max_connections > 4096 ||
        o->max_body > 1024 * 1024 || o->max_headers > 65536 || o->max_response > 1024 * 1024 ||
        o->max_response < 256 || (o->exposure != BARE_LOOPBACK_ONLY && o->exposure != BARE_STANDALONE) ||
        (o->host && (strlen(o->host) >= sizeof(server->host) || !bare_valid_header("Host", o->host))) ||
        (o->origin && (strlen(o->origin) >= sizeof(server->origin) || !bare_valid_header("Origin", o->origin)))) {
        return BARE_INVALID;
    }
    if ((o->tls_certificate == NULL) != (o->tls_private_key == NULL) ||
        (o->tls_certificate && !bare_http_tls_enabled())) return BARE_INVALID;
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

static bare_status setup_http(bare_server *server, const struct sockaddr_in *address)
{
    server->base = event_base_new();
    if (!server->base) return BARE_INTERNAL;
    server->http = evhttp_new(server->base);
    if (!server->http) return BARE_INTERNAL;
    bool tls = server->options.tls_certificate != NULL;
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
    if (status == BARE_OK) status = setup_http(server, &address);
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

bare_status bare_server_stop(bare_server *server, unsigned wait_ms)
{
    if (!server) return BARE_INVALID;
    if (server->joined) return BARE_OK;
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
    return BARE_OK;
}

bare_status bare_server_destroy(bare_server *server)
{
    if (!server) return BARE_INVALID;
    if (!server->joined) return BARE_BUSY;
    release_server(server);
    return BARE_OK;
}
