#ifndef BARE_H
#define BARE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BARE_VERSION "0.9.4"

typedef struct bare_request bare_request;
typedef struct bare_response bare_response;
typedef struct bare_server bare_server;
typedef struct bare_tracer bare_tracer;
typedef struct bare_logger bare_logger;
typedef struct bare_contract bare_contract;

typedef struct {
    const char *data;
    size_t len;
} bare_str;

#define BARE_STR(s) ((bare_str){(s), sizeof(s) - 1})

/* A growable byte buffer owned by the caller. Zero-initialize it to start
 * empty and release it with bare_buffer_free. When data is not NULL it is
 * NUL-terminated. failed is sticky: an allocation failure, a NULL view with a
 * length, an encoding error or growth past BARE_BUFFER_MAX sets it and later
 * writes do nothing. Not thread-safe; use one buffer per thread. */
#define BARE_BUFFER_MAX ((size_t)16 * 1024 * 1024)
typedef struct {
    char *data;
    size_t len, capacity;
    bool failed;
} bare_buffer;

void bare_buffer_append(bare_buffer *, bare_str);
/* Plain printf. Nothing is escaped: use bare_html_format for markup. */
void bare_buffer_printf(bare_buffer *, const char *format, ...)
    __attribute__((format(printf, 2, 3)));
void bare_buffer_free(bare_buffer *);

typedef enum {
    BARE_OK, BARE_BAD_INPUT, BARE_UNAUTHENTICATED, BARE_FORBIDDEN,
    BARE_NOT_FOUND, BARE_CONFLICT, BARE_TOO_LARGE, BARE_BUSY,
    BARE_DEADLINE, BARE_CANCELLED, BARE_IO, BARE_INVALID, BARE_INTERNAL,
    BARE_PRECONDITION_REQUIRED, BARE_PRECONDITION_FAILED
} bare_status;

typedef enum {
    BARE_GET = 1, BARE_POST, BARE_PUT, BARE_PATCH, BARE_DELETE, BARE_HEAD, BARE_OPTIONS
} bare_method;
const char *bare_method_name(bare_method);

/* BARE_OPTIONAL_SESSION runs the guard and continues without an actor when it
 * returns BARE_UNAUTHENTICATED. Other guard errors still stop the request. */
typedef enum {
    BARE_PUBLIC = 1, BARE_SESSION, BARE_API_TOKEN, BARE_WORKSPACE_MEMBER, BARE_OPTIONAL_SESSION
} bare_access;

typedef enum { BARE_LOOPBACK_ONLY, BARE_STANDALONE } bare_exposure;

typedef bare_response *(*bare_handler)(bare_request *);
typedef bare_status (*bare_guard)(bare_request *, bare_access);
typedef bare_status (*bare_middleware)(bare_request *);
typedef bare_response *(*bare_error_handler)(bare_request *, bare_status);

/* Before may return a request-owned response to stop dispatch. After runs for
 * each entered layer in reverse order, including on rejection. Layer arrays
 * and contexts stay alive until stop. Route layers run after authorization. */
typedef struct {
    bare_response *(*before)(bare_request *, void *context);
    void (*after)(bare_request *, bare_response *, void *context);
    void *context;
} bare_layer;

/* Callbacks run on a request worker, or on the caller of bare_test_request.
 * A guard authorizes protected routes and may attach request-owned identity.
 * Source, contracts and strings must remain valid for the app's lifetime. */
typedef struct {
    bare_method method;
    const char *path;
    bare_access access;
    bool api;
    bool output_many;
    const bare_contract *input;
    const bare_contract *output;
    bare_handler handler;
    const char *source;
    const bare_layer *layers;
    size_t layer_count;
    bool spool_body; /* POST, PUT or PATCH with an explicitly sized body. */
    size_t spool_max_bytes; /* Optional smaller route limit, including any multipart envelope. */
    bool conditional_write, idempotent_write; /* Advertise write headers in OpenAPI. */
    bool binary_output; /* API route with a file response. */
    const char *binary_media_type; /* Defaults to application/octet-stream. */
    const char *name; /* Optional unique identifier for URL generation. */
    /* Webhook or API client route: an unsafe request without Origin and
     * without Cookie passes in either exposure, form bodies included. A
     * present Origin must still match. Authenticate the caller in the guard. */
    bool machine;
} bare_route;

#define BARE_SOURCE_LINE_(n) #n
#define BARE_SOURCE_LINE(n) BARE_SOURCE_LINE_(n)
#define BARE_SOURCE __FILE__ ":" BARE_SOURCE_LINE(__LINE__)

typedef struct {
    const bare_route *routes;
    size_t route_count;
    bare_guard authorize;
    bare_middleware before;
    bare_error_handler on_error;
    void *context;
    const bare_layer *layers;
    size_t layer_count;
    bare_layer authorized; /* After successful guard, before protected route layers. */
    const char *public_origin; /* Optional canonical HTTP(S) origin for absolute URLs. */
    bool protect_session_writes; /* Require CSRF on every unsafe session/workspace route. */
} bare_app;

typedef void (*bare_host_task)(void *argument);
/* Called on a worker. On BARE_OK the host must call task(argument) exactly
 * once on the host thread, including during shutdown. On failure it must
 * never call the task. Do not wait for stop on a thread with unpumped tasks. */
typedef bare_status (*bare_host_dispatcher)(void *, bare_host_task, void *);

typedef struct {
    const char *listen_address; /* Numeric IPv4 and port. NULL means 127.0.0.1:0. */
    bare_exposure exposure;
    const char *host;           /* Exact HTTP Host. NULL uses the bound address. */
    const char *tls_certificate, *tls_private_key; /* PEM. Both required for direct TLS. */
    const char *origin;         /* Required for unsafe loopback requests. NULL derives it. */
    unsigned workers;
    unsigned queue_depth;
    unsigned max_inflight;
    unsigned max_connections;
    unsigned max_streams;
    unsigned max_websockets;
    unsigned timeout_ms;        /* Receive/send inactivity. */
    unsigned receive_ms;        /* Absolute connection-to-request time. */
    unsigned handler_ms;        /* Queue + handler cooperative deadline. */
    unsigned send_ms;           /* Absolute response duration for ordinary responses. */
    unsigned stream_ms;         /* Absolute stream duration. */
    unsigned websocket_idle_ms; /* Time without inbound bytes. */
    size_t max_body;
    size_t max_headers;
    size_t max_response;        /* Generated response ceiling. Defaults to 1 MiB, maximum 1 MiB. */
    bare_host_dispatcher dispatch_to_host;
    void *host_context;
    bool log_requests;          /* Log redacted HTTP completions. Defaults to JSON stderr when no logger is given. */
    bare_tracer *tracer;         /* Optional. Host keeps it alive through stop. */
    bool trust_traceparent;     /* Only behind a trusted proxy that manages parent context. */
    unsigned trace_capacity;    /* Redacted request history. Disabled at zero. Maximum 512. */
    const char *upload_directory; /* Existing private local directory. NULL disables upload routes. */
    size_t upload_bytes;          /* Spool body ceiling. Defaults to 8 MiB, maximum 64 MiB. */
    unsigned upload_slots;       /* Concurrent spooled bodies. Defaults to 4, maximum 32. */
    bool file_io;                /* Enable disk-backed downloads without uploads. */
    bare_logger *logger;         /* Optional. Keep it alive through successful stop. */
    bool measure_requests;       /* Collect bounded Prometheus request latency histograms. */
    /* Comma-separated numeric IPv4 or IPv6 proxy addresses, at most 16. Their
     * X-Forwarded-For hops set bare_request_client_ip. Copied at start. */
    const char *trusted_proxies;
    unsigned publish_queue;      /* Pending bare_server_publish messages. Defaults to 256, maximum 4096. */
    size_t publish_bytes;        /* Their topic and payload bytes. Defaults to 1 MiB, maximum 64 MiB. */
} bare_server_options;

typedef struct {
    uint64_t admitted, rejected, completed, cancelled;
    uint64_t queued, active, streams, websockets, connections, connection_rejects;
    uint64_t published, publish_rejects; /* bare_server_publish accepted, refused with BARE_BUSY. */
} bare_metrics;

/* Lifecycle functions are serialized by the host. App, callbacks and contexts
 * stay valid through successful stop. Start copies options and binds before
 * returning. Invalid routes return BARE_INVALID, bind failure returns BARE_IO. */
bare_status bare_app_check(const bare_app *app);
bare_status bare_server_start(const bare_app *app, const bare_server_options *options,
                              bare_server **out);
const char *bare_server_address(const bare_server *server); /* Borrowed until destroy. */
bare_metrics bare_server_metrics(bare_server *server);
/* A metrics snapshot for handlers. The in-process harness returns zeros. */
bare_metrics bare_request_metrics(const bare_request *request);
const char *bare_http_version(void);
bool bare_http_tls_enabled(void);
/* Stop closes admission, signals cancellation and waits for workers and host
 * tasks. A deadline leaves the handle live. Retry stop while pumping the host. */
bare_status bare_server_stop(bare_server *server, unsigned wait_ms);
bare_status bare_server_destroy(bare_server *server); /* BARE_BUSY before successful stop. */

/* Worker-only request access. Views and zeroed allocations live through the
 * callback. Auth context is borrowed from the request or the live app. */
void *bare_request_app_context(const bare_request *request);
const bare_route *bare_request_route(const bare_request *request);
bare_method bare_request_method(const bare_request *request);
bare_str bare_request_path(const bare_request *request);
bare_str bare_request_query(const bare_request *request);
/* Named path values are percent-decoded once. Treat them as untrusted input. */
bare_str bare_request_param(const bare_request *request, const char *name);
bare_str bare_request_header(const bare_request *request, const char *name);
bare_str bare_request_body(const bare_request *request);
/* The immediate numeric network peer, or an empty view in bare_test_request.
 * Forwarded headers cannot change this value. */
bare_str bare_request_peer(const bare_request *request);
/* The client address for rate limits and audit. When the peer is a trusted
 * proxy, the rightmost X-Forwarded-For hop that is not one, else the peer.
 * A request with two X-Forwarded-For headers is rejected with 400. */
bare_str bare_request_client_ip(const bare_request *request);
bare_str bare_request_cookie(const bare_request *request, const char *name);
void *bare_request_alloc(bare_request *request, size_t size);
void bare_request_set_actor(bare_request *request, const void *actor);
const void *bare_request_actor(const bare_request *request);
/* Scratch context set by application middleware for this request only. */
void bare_request_set_local(bare_request *, void *);
void *bare_request_local(const bare_request *);
uint64_t bare_request_id(const bare_request *request);
unsigned bare_request_remaining_ms(const bare_request *request);
bool bare_request_cancelled(const bare_request *request);
bare_status bare_request_dispatch_host(bare_request *request, bare_host_task task,
                                       void *argument);

/* These copy content into a request-owned response. Header values must be
 * single line. Request actors and session-protected responses are private. */
bare_response *bare_reply(bare_request *request, int code, const char *content_type,
                          bare_str body);
bare_response *bare_error(bare_request *request, bare_status status);
bare_status bare_response_header(bare_response *response, const char *name, const char *value);
int bare_response_status(const bare_response *response);
bare_response *bare_redirect(bare_request *request, const char *local_path);
bare_status bare_response_cookie(bare_response *response, const char *name, const char *value,
                                 unsigned max_age, bool secure);

typedef enum { BARE_STREAM_WAIT, BARE_STREAM_CHUNK, BARE_STREAM_END } bare_stream_result;
typedef struct {
    char *data;
    size_t capacity;
    size_t len;
} bare_stream_buffer;
/* Reactor callback. Keep it nonblocking and bounded. Context lives through
 * close, may be request-owned, and cannot be accessed from request workers
 * after their handler returns. Callback writes at most buffer->capacity. */
typedef bare_stream_result (*bare_stream_next)(void *context, bare_stream_buffer *buffer);
typedef void (*bare_stream_close)(void *context);
bare_response *bare_stream(bare_request *request, const char *content_type,
                           unsigned tick_ms, bare_stream_next next,
                           bare_stream_close close, void *context);

typedef struct {
    const char *name, *value;
} bare_header;

typedef struct {
    bare_method method;
    const char *target;
    const bare_header *headers;
    size_t header_count;
    bare_str body;
} bare_test_input;

typedef struct {
    int code;
    bare_str body;
    void *owned;
} bare_test_response;

/* Dispatch and policy are identical to network requests. The caller owns the
 * result and must destroy it, including after failed assertions. */
bare_status bare_test_request(const bare_app *app, const bare_test_input *input,
                              bare_test_response *out);
bare_str bare_test_header(const bare_test_response *response, const char *name);
void bare_test_response_destroy(bare_test_response *response);

#endif
