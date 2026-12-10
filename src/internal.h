#ifndef BARE_INTERNAL_H
#define BARE_INTERNAL_H

#include "bare.h"
#include "bare_trace.h"
#include <stdatomic.h>

#define BARE_LIMIT_HEADERS 64
#define BARE_LIMIT_PARAMS 16
#define BARE_LIMIT_RESPONSE_HEADERS 24
#define BARE_LIMIT_TARGET 4096
#define BARE_LIMIT_ALLOC (4 * 1024 * 1024)

struct bare_allocation;
struct bare_websocket_options;
struct bare_spool;
struct bare_file_body;
struct bare_cleanup;
struct bare_multipart;
struct bare_tx;

struct bare_response {
    int code;
    const char *content_type;
    bare_str body;
    bool body_borrowed;
    bool private_revalidate;
    bare_header headers[BARE_LIMIT_RESPONSE_HEADERS];
    size_t header_count;
    bare_request *request;
    bare_stream_next next;
    bare_stream_close close;
    void *stream_context;
    unsigned tick_ms;
    struct bare_websocket_options *websocket;
    struct bare_file_body *file;
};

struct bare_request {
    const bare_app *app;
    bare_server *server;
    const bare_route *route;
    const void *actor;
    void *local;
    bare_method method;
    bare_str path, query, body, peer, client;
    const char *csrf_token;
    unsigned allowed_methods;
    bool cross_origin_write, cross_origin_allowed, csrf_verified;
    struct bare_spool *spool;
    const struct bare_multipart *multipart;
    size_t upload_size;
    bare_header headers[BARE_LIMIT_HEADERS];
    bare_str params[BARE_LIMIT_PARAMS];
    size_t header_count;
    size_t max_response;
    struct bare_allocation *allocations;
    struct bare_cleanup *cleanups;
    size_t bytes_allocated;
    bare_response *response;
    uint64_t id, deadline;
    atomic_bool cancelled;
    bool metrics_scrape;
    bare_span *span;
    /* Request-scoped transaction from bare_request_tx. tx_end finishes it at
     * dispatch end and returns the response to send. */
    struct bare_tx *tx;
    const void *tx_db;
    bare_response *(*tx_end)(bare_request *, bare_response *);
};

uint64_t bare_now_ms(void);
void bare_request_init(bare_request *, const bare_app *, bare_method, size_t);
void bare_request_clear(bare_request *);
char *bare_copy(bare_request *, bare_str);
bool bare_on_cleanup(bare_request *, void (*cleanup)(void *), void *);
bool bare_request_target(bare_request *, const char *);
bool bare_add_request_header(bare_request *, const char *, const char *);
bool bare_valid_header(const char *, const char *);
bool bare_http_headers_valid(const bare_header *, size_t); /* Outbound caller headers. */
const bare_route *bare_find_route(const bare_app *, bare_method, const char *target);
bare_response *bare_dispatch(bare_request *);
int bare_status_http(bare_status);

#endif
