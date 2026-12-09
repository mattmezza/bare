#include "bare_middleware.h"
#include "internal.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

static bool equals(bare_str value, const char *text)
{
    return text && value.data && value.len == strlen(text) && !memcmp(value.data, text, value.len);
}

static void security_header(bare_response *response, const char *name, const char *value)
{
    for (size_t i = 0; response && i < response->header_count; ++i)
        if (!strcasecmp(response->headers[i].name, name)) return;
    bare_response_header(response, name, value);
}

static void security_after(bare_request *request, bare_response *response, void *context)
{
    const bare_security_options *options = context;
    security_header(response, "X-Frame-Options", "DENY");
    security_header(response, "Referrer-Policy", options && options->referrer_policy
        ? options->referrer_policy : "strict-origin-when-cross-origin");
    security_header(response, "Permissions-Policy", options && options->permissions_policy
        ? options->permissions_policy : "camera=(), microphone=(), geolocation=()");
    const char *policy = options ? options->content_security_policy : NULL;
    char built[4096] = {0};
    if (options && options->content_security_policy_for &&
        options->content_security_policy_for(request, built, sizeof(built), options->context) &&
        built[0] && !built[sizeof(built) - 1] && bare_valid_header("Content-Security-Policy", built))
        policy = built;
    if (policy) security_header(response, "Content-Security-Policy", policy);
    if (options && options->hsts)
        security_header(response, "Strict-Transport-Security", "max-age=31536000");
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
