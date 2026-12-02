#include "bare_http_client.h"
#include "curl_internal.h"
#include "http/url.h"
#include "internal.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

enum { HEADER_LIMIT = 32 * 1024, DEFAULT_BODY_LIMIT = 64 * 1024 };

typedef struct {
    char *body;
    size_t capacity, length, header_bytes;
    bool too_large;
} http_transfer;

static size_t receive_body(char *data, size_t size, size_t count, void *context)
{
    http_transfer *transfer = context;
    if (size && count > (transfer->capacity - transfer->length) / size) {
        transfer->too_large = true;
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

static bool send_headers(struct curl_slist **list, const bare_http_call *call, bool sends_body)
{
    bool has_type = false;
    for (size_t i = 0; i < call->header_count; ++i) {
        const bare_header *header = &call->headers[i];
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
    bool ok = send_headers(&headers, call, sends_body) &&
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
