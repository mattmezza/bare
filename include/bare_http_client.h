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

/* Fetch a URL that a user supplied, such as a link preview or an outgoing
 * webhook endpoint. Every connection must reach a public unicast address:
 * loopback, private, link-local, shared, documentation, benchmarking,
 * multicast, reserved, IPv4-mapped and unique local addresses are refused
 * when the socket opens, after DNS, so rebinding cannot bypass the check.
 * Proxies, URL credentials and cookies are disabled and TLS is verified. */
typedef struct {
    bare_method method;         /* BARE_GET or BARE_POST. */
    const char *url;            /* Absolute http:// or https:// URL, up to 2048 bytes. */
    bool require_https;
    const bare_header *headers; /* Same rules as bare_http_call headers. */
    size_t header_count;
    bare_str body;              /* POST only. Set Content-Type in headers. */
    char *buffer;               /* Caller storage for the response body. */
    size_t max_bytes;           /* Buffer capacity and body ceiling, up to 4 MiB. */
    bool truncate;              /* Keep the first max_bytes instead of returning BARE_TOO_LARGE. */
    unsigned connect_ms;        /* Per connection. Default 2 s, maximum 10 s. */
    unsigned timeout_ms;        /* Whole fetch with redirects. Default 5 s, maximum 60 s. */
    unsigned max_redirects;     /* GET only, up to 8. Every hop is checked again. */
    bool any_port;              /* Allow ports other than 80 and 443. */
    const char *user_agent;     /* Optional, up to 256 bytes. */
    const char *ca_file;        /* NULL uses the pinned libcurl build's system CA bundle. */
    bool allow_private;         /* Tests only: permits loopback and private addresses. */
} bare_public_request;

typedef struct {
    int status;              /* Final HTTP status, including 3xx when redirects run out. */
    bare_str body;           /* Prefix of the request buffer. */
    bool truncated;
    char content_type[128];  /* Empty when absent or longer than the field. */
    char url[2049];          /* URL of the final hop, for resolving relative links. */
} bare_public_response;

/* NETWORK=1 and the host's bare_curl_init() are required. Call on a worker,
 * job or task thread, outside write transactions; the call blocks for up to
 * timeout_ms and is not tied to a request's cancellation. Arguments are
 * borrowed for the call. A completed reply returns BARE_OK whatever its
 * status. BARE_FORBIDDEN means the URL, a redirect or every resolved address
 * was not an allowed public destination. Other failures return BARE_INVALID,
 * BARE_TOO_LARGE, BARE_DEADLINE or BARE_IO and leave the response empty. */
bare_status bare_public_fetch(const bare_public_request *, bare_public_response *);

#endif
