#ifndef BARE_MIDDLEWARE_H
#define BARE_MIDDLEWARE_H

#include "bare.h"

/* Layer configs are immutable and borrowed through successful server stop. */
typedef struct {
    const char *content_security_policy;
    const char *referrer_policy; /* Defaults to strict-origin-when-cross-origin. */
    bool hsts;                  /* Enable on an HTTPS origin only. */
} bare_security_options;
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
     * use the immediate peer. Install after auth to use a verified actor. */
    bare_str (*key)(bare_request *, void *context);
    void *context;
} bare_rate_options;
bare_status bare_rate_open(const bare_rate_options *, bare_rate_limiter **out);
bare_layer bare_rate_limit(bare_rate_limiter *);
void bare_rate_close(bare_rate_limiter *); /* Only after the layer stops. */

#endif
