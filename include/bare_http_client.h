#ifndef BARE_HTTP_CLIENT_H
#define BARE_HTTP_CLIENT_H

#include "bare.h"

typedef struct {
    bare_method method;
    const char *target; /* Encoded path and optional query on the configured origin. */
    const bare_header *headers;
    size_t header_count;
    bare_str body;
} bare_http_call;

typedef struct {
    char *body;
    size_t body_capacity;
    char *headers; /* Optional normalized response headers. */
    size_t headers_capacity;
} bare_http_buffers;

typedef struct {
    int status;
    bare_str body, headers; /* Headers are one name:value pair per LF-terminated line. */
} bare_http_result;

typedef struct {
    void *context;
    /* Called synchronously. Borrow arguments only for this call. Copy result
     * bytes into the supplied buffers and return views of their prefixes.
     * Implementations shared across workers must be safe for concurrent calls. */
    bare_status (*send)(void *, const bare_request *, const bare_http_call *,
                        bare_http_buffers, bare_http_result *);
} bare_http_client;

/* Call on a worker or host thread, outside write transactions. Pass the active
 * request for cancellation and its remaining deadline, or NULL in a job.
 * A completed 2xx–5xx reply returns BARE_OK. Inspect result.status separately.
 * Use separate input and output buffers. Results borrow caller-owned buffers
 * until reuse. Bytes need not end in NUL.
 * No partial result is published on failure. Zero body capacity accepts
 * only an empty body. A zero header capacity skips header capture. */
bare_status bare_http_send(const bare_http_client *, const bare_request *, const bare_http_call *,
                           bare_http_buffers, bare_http_result *);
bare_str bare_http_response_header(const bare_http_result *, const char *name); /* First match. */

typedef struct {
    const char *origin; /* Operator-configured https:// host and optional port, no path. */
    const char *ca_file; /* NULL uses the pinned libcurl build's system CA bundle. */
    unsigned timeout_ms; /* Default 5 seconds, maximum 60 seconds. */
    size_t max_response; /* Default 64 KiB, maximum 4 MiB. */
} bare_http_options;

/* NETWORK=1 and the host's bare_curl_init() are required. Options and their
 * strings stay alive through calls. Verifies HTTPS, disables redirects and
 * performs no application retries. Each call uses its own connection state. */
bare_status bare_curl_http(const bare_http_options *, bare_http_client *);

#endif
