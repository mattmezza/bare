#ifndef BARE_MIDDLEWARE_H
#define BARE_MIDDLEWARE_H

#include "bare_db.h"

/* Layer configs are immutable and borrowed through successful server stop. */
typedef struct {
    const char *content_security_policy;
    const char *referrer_policy; /* Defaults to strict-origin-when-cross-origin. */
    bool hsts;                  /* Enable on an HTTPS origin only. */
    const char *permissions_policy; /* Defaults to camera=(), microphone=(), geolocation=(). */
    /* Optional per-request policy, called on the request worker after the
     * handler. Write one NUL-terminated line of at most capacity bytes and
     * return true, or return false to send content_security_policy. */
    bool (*content_security_policy_for)(bare_request *, char *buffer, size_t capacity, void *context);
    void *context;
} bare_security_options;
/* An app layer. A header the handler already set is left unchanged. */
bare_layer bare_security_headers(const bare_security_options *);

#define BARE_METHOD_BIT(method) (1U << (method))
typedef struct {
    const char *origin;          /* One exact HTTPS or HTTP origin. */
    unsigned methods;           /* A mask built with BARE_METHOD_BIT. */
    const char *allow_headers;   /* Comma-separated header names, or NULL. */
    const char *expose_headers;  /* Comma-separated header names, or NULL. */
    unsigned max_age_seconds;
} bare_cors_options;
/* Install at app scope so the layer can answer browser preflights. It never
 * grants cookie credentials. Cross-origin writes require a bearer route. */
bare_layer bare_cors(const bare_cors_options *);

typedef struct bare_rate_limiter bare_rate_limiter;
typedef struct {
    unsigned requests;
    unsigned window_ms;
    size_t capacity; /* Maximum simultaneous keys. */
    /* Optional worker callback returning a short borrowed key. By default
     * use bare_request_client_ip. Install after auth to use a verified actor. */
    bare_str (*key)(bare_request *, void *context);
    void *context;
    bool skip_without_key; /* Explicit exemption when the callback returns an empty view. */
    bare_db *shared;       /* Optional migrated SQLite ledger shared by same-host processes. */
    const char *bucket;    /* Required with shared. Same policy and name across processes. */
} bare_rate_options;
bare_status bare_rate_open(const bare_rate_options *, bare_rate_limiter **out);
/* Consume one request for a trusted key (1–96 bytes). On BARE_OK, zero means
 * admitted and a positive retry interval means throttled. The request may be
 * NULL for a native caller. The key is only borrowed for the call. */
bare_status bare_rate_take(bare_rate_limiter *, const bare_request *, bare_str key, unsigned *retry_ms);
bare_layer bare_rate_limit(bare_rate_limiter *);
/* Decisions with a positive Retry-After interval, since this limiter opened. */
uint64_t bare_rate_rejections(const bare_rate_limiter *);
void bare_rate_close(bare_rate_limiter *); /* Only after the layer stops. */

#endif
