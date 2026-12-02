#include "bare_middleware.h"
#include "internal.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static bool equals(bare_str value, const char *text)
{
    return text && value.data && value.len == strlen(text) && !memcmp(value.data, text, value.len);
}

static void security_after(bare_request *request, bare_response *response, void *context)
{
    (void)request;
    const bare_security_options *options = context;
    bare_response_header(response, "X-Frame-Options", "DENY");
    bare_response_header(response, "Referrer-Policy", options && options->referrer_policy
        ? options->referrer_policy : "strict-origin-when-cross-origin");
    bare_response_header(response, "Permissions-Policy", "camera=(), microphone=(), geolocation=()");
    if (options && options->content_security_policy)
        bare_response_header(response, "Content-Security-Policy", options->content_security_policy);
    if (options && options->hsts)
        bare_response_header(response, "Strict-Transport-Security", "max-age=31536000");
}

bare_layer bare_security_headers(const bare_security_options *options)
{
    return (bare_layer){.after = security_after, .context = (void *)options};
}

static bool requested_headers_allowed(bare_str requested, const char *allowed)
{
    if (!requested.data) return true;
    if (!allowed || requested.len > 1024 || strlen(allowed) > 1024) return false;
    const char *start = requested.data;
    const char *limit = start + requested.len;
    while (start < limit) {
        const char *end = memchr(start, ',', (size_t)(limit - start));
        if (!end) end = limit;
        const char *first = start;
        const char *last = end;
        while (first < last && (*first == ' ' || *first == '\t')) ++first;
        while (last > first && (last[-1] == ' ' || last[-1] == '\t')) --last;
        size_t length = (size_t)(last - first);
        if (!length) return false;
        bool found = false;
        for (const char *candidate = allowed; *candidate; ) {
            while (*candidate == ' ' || *candidate == '\t') ++candidate;
            const char *next = candidate + strcspn(candidate, ",");
            const char *trimmed = next;
            while (trimmed > candidate && (trimmed[-1] == ' ' || trimmed[-1] == '\t')) --trimmed;
            if ((size_t)(trimmed - candidate) == length && !strncasecmp(candidate, first, length)) {
                found = true;
                break;
            }
            candidate = *next ? next + 1 : next;
        }
        if (!found) return false;
        start = end == limit ? end : end + 1;
        if (start == limit && end != limit) return false;
    }
    return true;
}

static bool configured_origin(const char *origin)
{
    if (!origin || strlen(origin) > 255) return false;
    const char *separator = strstr(origin, "://");
    if (!separator || (strncmp(origin, "https://", 8) && strncmp(origin, "http://", 7))) return false;
    const char *authority = separator + 3;
    return *authority && !strpbrk(authority, "/?#@, \t\r\n");
}

static bare_response *cors_before(bare_request *request, void *context)
{
    const bare_cors_options *options = context;
    bare_str origin = bare_request_header(request, "Origin");
    bare_str method = bare_request_header(request, "Access-Control-Request-Method");
    bool preflight = request->method == BARE_OPTIONS && method.data;
    if (!options || !configured_origin(options->origin) || !equals(origin, options->origin))
        return preflight ? bare_error(request, BARE_FORBIDDEN) : NULL;
    if (!preflight) {
        request->cross_origin_allowed |= (options->methods & BARE_METHOD_BIT(request->method)) != 0;
        return NULL;
    }
    for (bare_method verb = BARE_GET; verb <= BARE_OPTIONS; ++verb) {
        unsigned bit = BARE_METHOD_BIT(verb);
        const char *name = bare_method_name(verb);
        if (!equals(method, name) || !(options->methods & bit) || !(request->allowed_methods & bit)) continue;
        if (!requested_headers_allowed(bare_request_header(request, "Access-Control-Request-Headers"),
                                      options->allow_headers)) break;
        bare_response *response = bare_reply(request, 204, "text/plain", BARE_STR(""));
        char age[16];
        snprintf(age, sizeof(age), "%u", options->max_age_seconds);
        if (bare_response_header(response, "Access-Control-Allow-Methods", name) != BARE_OK ||
            bare_response_header(response, "Access-Control-Max-Age", age) != BARE_OK ||
            (options->allow_headers &&
             bare_response_header(response, "Access-Control-Allow-Headers", options->allow_headers) != BARE_OK))
            return bare_error(request, BARE_INTERNAL);
        return response;
    }
    return bare_error(request, BARE_FORBIDDEN);
}

static void cors_after(bare_request *request, bare_response *response, void *context)
{
    const bare_cors_options *options = context;
    bool preflight = request->method == BARE_OPTIONS &&
                     bare_request_header(request, "Access-Control-Request-Method").data;
    bare_response_header(response, "Vary", preflight
        ? "Origin, Access-Control-Request-Method, Access-Control-Request-Headers" : "Origin");
    if (!options || !configured_origin(options->origin) ||
        !equals(bare_request_header(request, "Origin"), options->origin) ||
        (preflight && bare_response_status(response) != 204) ||
        (!preflight && !(options->methods & BARE_METHOD_BIT(request->method)))) return;
    bare_response_header(response, "Access-Control-Allow-Origin", options->origin);
    if (!preflight && options->expose_headers)
        bare_response_header(response, "Access-Control-Expose-Headers", options->expose_headers);
}

bare_layer bare_cors(const bare_cors_options *options)
{
    return (bare_layer){.before = cors_before, .after = cors_after, .context = (void *)options};
}

typedef struct {
    char key[96];
    size_t length;
    uint64_t expires;
    unsigned used;
} rate_entry;

struct bare_rate_limiter {
    pthread_mutex_t mutex;
    bare_rate_options options;
    rate_entry *entries;
};

bare_status bare_rate_open(const bare_rate_options *options, bare_rate_limiter **out)
{
    if (!out) return BARE_INVALID;
    *out = NULL;
    if (!options || !options->requests || !options->window_ms ||
        !options->capacity || options->capacity > 4096) return BARE_INVALID;
    bare_rate_limiter *limit = calloc(1, sizeof(*limit));
    if (!limit) return BARE_INTERNAL;
    limit->entries = calloc(options->capacity, sizeof(*limit->entries));
    if (!limit->entries || pthread_mutex_init(&limit->mutex, NULL)) {
        free(limit->entries);
        free(limit);
        return BARE_INTERNAL;
    }
    limit->options = *options;
    *out = limit;
    return BARE_OK;
}

void bare_rate_close(bare_rate_limiter *limit)
{
    if (!limit) return;
    pthread_mutex_destroy(&limit->mutex);
    free(limit->entries);
    free(limit);
}

static unsigned rate_retry_ms(bare_rate_limiter *limit, bare_str key, uint64_t now)
{
    rate_entry *available = NULL;
    unsigned retry = limit->options.window_ms;
    pthread_mutex_lock(&limit->mutex);
    for (size_t i = 0; i < limit->options.capacity; ++i) {
        rate_entry *entry = &limit->entries[i];
        if (entry->expires <= now) {
            if (!available) available = entry;
        } else if (entry->length == key.len && !memcmp(entry->key, key.data, key.len)) {
            if (entry->used < limit->options.requests) {
                ++entry->used;
                retry = 0;
            } else {
                retry = (unsigned)(entry->expires - now);
            }
            available = NULL;
            break;
        }
    }
    if (available) {
        memcpy(available->key, key.data, key.len);
        available->length = key.len;
        available->expires = now + limit->options.window_ms;
        available->used = 1;
        retry = 0;
    }
    pthread_mutex_unlock(&limit->mutex);
    return retry;
}

static bare_response *rate_before(bare_request *request, void *context)
{
    bare_rate_limiter *limit = context;
    if (!limit) return bare_error(request, BARE_INVALID);
    bare_str key = limit->options.key ? limit->options.key(request, limit->options.context)
                                       : bare_request_peer(request);
    if (!key.data && !limit->options.key) key = BARE_STR("local");
    if (!key.data || !key.len || key.len > sizeof(limit->entries[0].key))
        return bare_error(request, BARE_INVALID);
    unsigned retry = rate_retry_ms(limit, key, bare_now_ms());
    if (!retry) return NULL;
    bare_response *response = bare_reply(request, 429, "application/json",
                                         BARE_STR("{\"error\":{\"status\":429}}\n"));
    char seconds[16];
    snprintf(seconds, sizeof(seconds), "%u", retry / 1000 + (retry % 1000 != 0));
    return bare_response_header(response, "Retry-After", seconds) == BARE_OK
        ? response : bare_error(request, BARE_INTERNAL);
}

bare_layer bare_rate_limit(bare_rate_limiter *limit)
{
    return (bare_layer){.before = rate_before, .context = limit};
}
