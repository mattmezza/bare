#include "bare_http_client.h"
#include "curl_internal.h"
#include "http/url.h"
#include "internal.h"

#include <arpa/inet.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>

enum { HEADER_LIMIT = 32 * 1024, DEFAULT_BODY_LIMIT = 64 * 1024 };

typedef struct {
    char *body;
    size_t capacity, length, header_bytes;
    bool too_large, truncate, truncated;
} http_transfer;

static size_t receive_body(char *data, size_t size, size_t count, void *context)
{
    http_transfer *transfer = context;
    if (size && count > (transfer->capacity - transfer->length) / size) {
        if (transfer->truncate) {
            memcpy(transfer->body + transfer->length, data, transfer->capacity - transfer->length);
            transfer->length = transfer->capacity;
            transfer->truncated = true;
        } else {
            transfer->too_large = true;
        }
        return CURL_WRITEFUNC_ERROR;
    }
    size_t length = size * count;
    if (length) memcpy(transfer->body + transfer->length, data, length);
    transfer->length += length;
    return length;
}

static size_t count_headers(char *data, size_t size, size_t count, void *context)
{
    (void)data;
    http_transfer *transfer = context;
    if (size && count > (HEADER_LIMIT - transfer->header_bytes) / size) {
        transfer->too_large = true;
        return CURL_WRITEFUNC_ERROR;
    }
    size_t length = size * count;
    transfer->header_bytes += length;
    return length;
}

static bool add_header(struct curl_slist **list, const char *line)
{
    struct curl_slist *next = curl_slist_append(*list, line);
    if (!next) return false;
    *list = next;
    return true;
}

static bool send_headers(struct curl_slist **list, const bare_header *headers, size_t count, bool sends_body)
{
    bool has_type = false;
    for (size_t i = 0; i < count; ++i) {
        const bare_header *header = &headers[i];
        char line[8192];
        int length = *header->value ? snprintf(line, sizeof(line), "%s: %s", header->name, header->value)
                                   : snprintf(line, sizeof(line), "%s;", header->name);
        if (length <= 0 || (size_t)length >= sizeof(line) || !add_header(list, line)) return false;
        if (!strcasecmp("Content-Type", header->name)) has_type = true;
    }
    return !sends_body || (add_header(list, "Expect:") && (has_type || add_header(list, "Content-Type:")));
}

static bare_status copy_headers(CURL *curl, bare_http_buffers buffers, bare_str *out)
{
    if (!buffers.headers_capacity) return BARE_OK;
    size_t used = 0;
    struct curl_header *header = NULL;
    while ((header = curl_easy_nextheader(curl, CURLH_HEADER, -1, header))) {
        if (!bare_valid_header(header->name, header->value)) return BARE_IO;
        size_t name = strlen(header->name), value = strlen(header->value);
        if (name + value + 2 > buffers.headers_capacity - used) return BARE_TOO_LARGE;
        memcpy(buffers.headers + used, header->name, name);
        used += name;
        buffers.headers[used++] = ':';
        memcpy(buffers.headers + used, header->value, value);
        used += value;
        buffers.headers[used++] = '\n';
    }
    *out = (bare_str){buffers.headers, used};
    return BARE_OK;
}

static bare_status curl_send(void *context, const bare_request *parent, const bare_http_call *call,
                             bare_http_buffers buffers, bare_http_result *out)
{
    const bare_http_options *options = context;
    CURL *curl = curl_easy_init();
    if (!curl) return BARE_INTERNAL;
    size_t limit = options->max_response ? options->max_response : DEFAULT_BODY_LIMIT;
    http_transfer transfer = {.body = buffers.body,
        .capacity = buffers.body_capacity < limit ? buffers.body_capacity : limit};
    const bare_curl_endpoint connection = {.ca_file = options->ca_file, .timeout_ms = options->timeout_ms};
    struct curl_slist *headers = NULL;
    bool sends_body = call->body.len || call->method == BARE_POST ||
                      call->method == BARE_PUT || call->method == BARE_PATCH;
    bool ok = send_headers(&headers, call->headers, call->header_count, sends_body) &&
        bare_curl_configure(curl, &connection, options->origin, "https", parent) &&
        curl_easy_setopt(curl, CURLOPT_REQUEST_TARGET, call->target) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, count_headers) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_HEADERDATA, &transfer) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receive_body) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &transfer) == CURLE_OK;
    if (ok && sends_body) {
        ok = curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)call->body.len) == CURLE_OK &&
             curl_easy_setopt(curl, CURLOPT_POSTFIELDS, call->body.len ? call->body.data : "") == CURLE_OK;
    }
    if (ok && call->method == BARE_HEAD) ok = curl_easy_setopt(curl, CURLOPT_NOBODY, 1L) == CURLE_OK;
    if (ok) ok = curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, bare_method_name(call->method)) == CURLE_OK;
    bare_status status = ok ? bare_curl_result(curl_easy_perform(curl), parent) : BARE_INTERNAL;
    if (transfer.too_large) status = BARE_TOO_LARGE;
    if (status == BARE_OK) {
        long code = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
        if (code < 200 || code > 599) status = BARE_IO;
        else {
            out->status = (int)code;
            out->body = (bare_str){buffers.body, transfer.length};
            status = copy_headers(curl, buffers, &out->headers);
        }
    }
    curl_easy_cleanup(curl);
    curl_slist_free_all(headers);
    return status;
}

bare_status bare_curl_http(const bare_http_options *options, bare_http_client *out)
{
    if (!out) return BARE_INVALID;
    *out = (bare_http_client){0};
    if (!options || !bare_origin_valid(options->origin) || strncmp(options->origin, "https://", 8) ||
        options->timeout_ms > 60000 || options->max_response > BARE_LIMIT_ALLOC) return BARE_INVALID;
    *out = (bare_http_client){.context = (void *)options, .send = curl_send};
    return BARE_OK;
}

static bool public_address(const struct curl_sockaddr *address)
{
    if (address->family == AF_INET) {
        static const struct { uint32_t network, mask; } refused[] = {
            {0x00000000, 0xff000000}, {0x0a000000, 0xff000000}, /* This network, private. */
            {0x64400000, 0xffc00000}, {0x7f000000, 0xff000000}, /* Shared address space, loopback. */
            {0xa9fe0000, 0xffff0000}, {0xac100000, 0xfff00000}, /* Link-local, private. */
            {0xc0000000, 0xffffff00}, {0xc0000200, 0xffffff00}, /* Protocol assignments, documentation. */
            {0xc0586300, 0xffffff00}, {0xc0a80000, 0xffff0000}, /* 6to4 relay, private. */
            {0xc6120000, 0xfffe0000}, {0xc6336400, 0xffffff00}, /* Benchmarking, documentation. */
            {0xcb007100, 0xffffff00}, {0xe0000000, 0xe0000000}, /* Documentation, multicast and reserved. */
        };
        struct sockaddr_in in;
        memcpy(&in, &address->addr, sizeof(in));
        uint32_t ip = ntohl(in.sin_addr.s_addr);
        for (size_t i = 0; i < sizeof(refused) / sizeof(*refused); ++i)
            if ((ip & refused[i].mask) == refused[i].network) return false;
        return true;
    }
    if (address->family != AF_INET6) return false;
    struct sockaddr_in6 in6;
    memcpy(&in6, &address->addr, sizeof(in6));
    const unsigned char *b = in6.sin6_addr.s6_addr;
    /* Global unicast 2000::/3 only, without IETF special-purpose 2001::/23,
     * documentation 2001:db8::/32 and 3fff::/20, and 6to4 2002::/16. */
    return (b[0] & 0xe0) == 0x20 && !(b[0] == 0x20 && b[1] == 0x01 && (b[2] & 0xfe) == 0) &&
           !(b[0] == 0x20 && b[1] == 0x01 && b[2] == 0x0d && b[3] == 0xb8) &&
           !(b[0] == 0x20 && b[1] == 0x02) && !(b[0] == 0x3f && b[1] == 0xff && (b[2] & 0xf0) == 0);
}

typedef struct { bool allow_private, refused; } public_guard;

static curl_socket_t open_public(void *context, curlsocktype purpose, struct curl_sockaddr *address)
{
    public_guard *guard = context;
    (void)purpose;
    if (!guard->allow_private && !public_address(address)) {
        guard->refused = true;
        return CURL_SOCKET_BAD;
    }
    return socket(address->family, address->socktype | SOCK_CLOEXEC, address->protocol);
}

static bool public_url(const bare_public_request *request, const char *url)
{
    size_t length = strnlen(url, 2049);
    if (length > 2048 || (strncmp(url, "https://", 8) && (request->require_https || strncmp(url, "http://", 7))))
        return false;
    for (size_t i = 0; i < length; ++i)
        if ((unsigned char)url[i] <= ' ' || url[i] == 127 || url[i] == '\\') return false;
    CURLU *parts = curl_url();
    char *host = NULL, *port = NULL;
    bool valid = parts && curl_url_set(parts, CURLUPART_URL, url, CURLU_DISALLOW_USER) == CURLUE_OK &&
        curl_url_get(parts, CURLUPART_HOST, &host, 0) == CURLUE_OK && *host &&
        curl_url_get(parts, CURLUPART_PORT, &port, CURLU_DEFAULT_PORT) == CURLUE_OK &&
        (request->any_port || !strcmp(port, "80") || !strcmp(port, "443"));
    curl_free(host);
    curl_free(port);
    curl_url_cleanup(parts);
    return valid;
}

static bool valid_public(const bare_public_request *request)
{
    return (request->method == BARE_GET || request->method == BARE_POST) && request->url &&
        bare_http_headers_valid(request->headers, request->header_count) &&
        (!request->body.len || (request->body.data && request->method == BARE_POST)) &&
        request->body.len <= BARE_LIMIT_ALLOC && (!request->max_bytes || request->buffer) &&
        request->max_bytes <= BARE_LIMIT_ALLOC && request->connect_ms <= 10000 &&
        request->timeout_ms <= 60000 && request->max_redirects <= 8 &&
        (!request->user_agent || (strnlen(request->user_agent, 257) <= 256 &&
                                  bare_valid_header("User-Agent", request->user_agent)));
}

static bool configure_public(CURL *curl, const bare_public_request *request, public_guard *guard,
                             struct curl_slist *headers, http_transfer *transfer)
{
    bool post = request->method == BARE_POST;
    /* The pinned libcurl is built without proxy, cookie and netrc support. */
    return curl_easy_setopt(curl, CURLOPT_DISALLOW_USERNAME_IN_URL, 1L) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_OPENSOCKETFUNCTION, open_public) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_OPENSOCKETDATA, guard) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, count_headers) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_HEADERDATA, transfer) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receive_body) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, transfer) == CURLE_OK &&
        (!request->user_agent || curl_easy_setopt(curl, CURLOPT_USERAGENT, request->user_agent) == CURLE_OK) &&
        (!post || (curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)request->body.len) == CURLE_OK &&
                   curl_easy_setopt(curl, CURLOPT_POSTFIELDS, request->body.len ? request->body.data : "") == CURLE_OK));
}

bare_status bare_public_fetch(const bare_public_request *request, bare_public_response *out)
{
    if (!out) return BARE_INVALID;
    *out = (bare_public_response){0};
    if (!request || !valid_public(request)) return BARE_INVALID;
    if (!public_url(request, request->url)) return BARE_FORBIDDEN;
    CURL *curl = curl_easy_init();
    if (!curl) return BARE_INTERNAL;
    char url[2049];
    snprintf(url, sizeof(url), "%s", request->url);
    public_guard guard = {.allow_private = request->allow_private};
    http_transfer transfer = {.body = request->buffer, .capacity = request->max_bytes, .truncate = request->truncate};
    struct curl_slist *headers = NULL;
    bool post = request->method == BARE_POST;
    uint64_t deadline = bare_now_ms() + (request->timeout_ms ? request->timeout_ms : 5000);
    unsigned connect = request->connect_ms ? request->connect_ms : 2000;
    bare_status status = send_headers(&headers, request->headers, request->header_count, post) &&
        configure_public(curl, request, &guard, headers, &transfer) ? BARE_OK : BARE_INTERNAL;
    long code = 0;
    for (unsigned hop = 0; status == BARE_OK; ++hop) {
        uint64_t now = bare_now_ms();
        if (now >= deadline) {
            status = BARE_DEADLINE;
            break;
        }
        unsigned remaining = (unsigned)(deadline - now);
        const bare_curl_endpoint connection = {.ca_file = request->ca_file, .timeout_ms = remaining};
        transfer.length = transfer.header_bytes = 0;
        transfer.truncated = guard.refused = false;
        if (!bare_curl_configure(curl, &connection, url, request->require_https ? "https" : "http,https", NULL) ||
            curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, (long)(connect < remaining ? connect : remaining)) != CURLE_OK) {
            status = BARE_INTERNAL;
            break;
        }
        CURLcode result = curl_easy_perform(curl);
        if (result == CURLE_WRITE_ERROR && transfer.truncated) result = CURLE_OK;
        status = transfer.too_large ? BARE_TOO_LARGE : result != CURLE_OK && guard.refused ? BARE_FORBIDDEN :
                 bare_curl_result(result, NULL);
        if (status != BARE_OK) break;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
        char *next = NULL;
        if (code < 300 || code > 399 || post || hop == request->max_redirects ||
            curl_easy_getinfo(curl, CURLINFO_REDIRECT_URL, &next) != CURLE_OK || !next) break;
        if (!public_url(request, next)) status = BARE_FORBIDDEN;
        else snprintf(url, sizeof(url), "%s", next);
    }
    char *type = NULL;
    if (status == BARE_OK && (code < 100 || code > 599)) status = BARE_IO;
    if (status == BARE_OK) {
        *out = (bare_public_response){.status = (int)code, .body = {request->buffer, transfer.length},
            .truncated = transfer.truncated};
        if (curl_easy_getinfo(curl, CURLINFO_CONTENT_TYPE, &type) == CURLE_OK && type &&
            strlen(type) < sizeof(out->content_type)) strcpy(out->content_type, type);
        strcpy(out->url, url);
    }
    curl_easy_cleanup(curl);
    curl_slist_free_all(headers);
    return status;
}
