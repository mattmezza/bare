#include "bare_http_client.h"
#include "http/url.h"
#include "internal.h"

#include <string.h>
#include <strings.h>

static bool valid_target(const char *target)
{
    size_t length = target ? strnlen(target, BARE_LIMIT_TARGET + 1) : 0;
    if (!length || length > BARE_LIMIT_TARGET || target[0] != '/' || target[1] == '/') return false;
    for (size_t i = 0; i < length; ++i) {
        unsigned char c = (unsigned char)target[i];
        if (c == '%') {
            if (length - i < 3 || bare_hex_digit((unsigned char)target[i + 1]) < 0 ||
                bare_hex_digit((unsigned char)target[i + 2]) < 0) return false;
            i += 2;
        } else if (!bare_url_unreserved(c) && !strchr("/?:@!$&'()*+,;=", c)) return false;
    }
    return true;
}

static bool managed_header(const char *name)
{
    static const char *const names[] = {
        "Host", "Connection", "Keep-Alive", "Content-Length", "Transfer-Encoding", "Expect",
        "Upgrade", "TE", "Trailer", "Accept-Encoding",
    };
    if (!strncasecmp(name, "Proxy-", 6)) return true;
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i)
        if (!strcasecmp(name, names[i])) return true;
    return false;
}

bool bare_http_headers_valid(const bare_header *headers, size_t count)
{
    if (count > 32 || (count && !headers)) return false;
    size_t remaining = 8192;
    for (size_t i = 0; i < count; ++i) {
        const bare_header *header = &headers[i];
        if (!header->name || !header->value) return false;
        size_t name = strnlen(header->name, 129);
        size_t value = strnlen(header->value, 8193);
        if (name > 128 || name + value + 4 > remaining ||
            !bare_valid_header(header->name, header->value) || managed_header(header->name)) return false;
        remaining -= name + value + 4;
    }
    return true;
}

static bool valid_result(bare_str value, const char *data, size_t capacity)
{
    return value.len <= capacity && (value.data == data || (!value.data && !value.len));
}

bare_status bare_http_send(const bare_http_client *client, const bare_request *parent, const bare_http_call *call,
                           bare_http_buffers buffers, bare_http_result *out)
{
    if (!out) return BARE_INVALID;
    *out = (bare_http_result){0};
    if (!client || !client->send || !call || !*bare_method_name(call->method) ||
        !valid_target(call->target) || !bare_http_headers_valid(call->headers, call->header_count) ||
        (call->body.len && (!call->body.data || call->method == BARE_HEAD || call->method == BARE_GET)) ||
        (buffers.body_capacity && !buffers.body) || (buffers.headers_capacity && !buffers.headers))
        return BARE_INVALID;
    if (call->body.len > BARE_LIMIT_ALLOC) return BARE_TOO_LARGE;
    if (parent && !bare_request_remaining_ms(parent))
        return atomic_load(&parent->cancelled) ? BARE_CANCELLED : BARE_DEADLINE;
    bare_http_result result = {0};
    bare_status status = client->send(client->context, parent, call, buffers, &result);
    if (parent && !bare_request_remaining_ms(parent))
        return atomic_load(&parent->cancelled) ? BARE_CANCELLED : BARE_DEADLINE;
    if (status != BARE_OK) return status;
    if (result.status < 200 || result.status > 599 ||
        !valid_result(result.body, buffers.body, buffers.body_capacity) ||
        !valid_result(result.headers, buffers.headers, buffers.headers_capacity)) return BARE_INTERNAL;
    *out = result;
    return BARE_OK;
}

bare_str bare_http_response_header(const bare_http_result *response, const char *name)
{
    if (!response || !name || !*name) return (bare_str){0};
    bare_str headers = response->headers;
    size_t length = strlen(name);
    while (headers.len) {
        const char *end = memchr(headers.data, '\n', headers.len);
        size_t line = end ? (size_t)(end - headers.data) : headers.len;
        if (line > length && headers.data[length] == ':' && !strncasecmp(name, headers.data, length))
            return (bare_str){headers.data + length + 1, line - length - 1};
        if (!end) break;
        headers = (bare_str){end + 1, headers.len - line - 1};
    }
    return (bare_str){0};
}

#ifndef BARE_ENABLE_CURL
bare_status bare_curl_http(const bare_http_options *options, bare_http_client *out)
{
    (void)options;
    if (out) *out = (bare_http_client){0};
    return BARE_INVALID;
}

bare_status bare_public_fetch(const bare_public_request *request, bare_public_response *out)
{
    (void)request;
    if (out) *out = (bare_public_response){0};
    return BARE_INVALID;
}
#endif
