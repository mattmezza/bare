#include "curl_internal.h"
#include "bare_webhook.h"
#include "telemetry/otlp.h"

#include <event2/buffer.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static bool endpoint(const bare_curl_endpoint *config, const char *scheme)
{
    if (!config || !config->endpoint || strlen(config->endpoint) > 1024 ||
        strncmp(config->endpoint, scheme, strlen(scheme)) ||
        strpbrk(config->endpoint, "?#@\\\r\n\t ") || config->timeout_ms > 60000 ||
        (!config->username != !config->password)) return false;
    CURLU *url = curl_url();
    if (!url) return false;
    bool parsed = curl_url_set(url, CURLUPART_URL, config->endpoint, CURLU_DISALLOW_USER) == CURLUE_OK;
    curl_url_cleanup(url);
    const curl_version_info_data *version = curl_version_info(CURLVERSION_NOW);
    return parsed && version && version->ssl_version && !strncmp(version->ssl_version, "OpenSSL/", 8);
}

static int progress(void *context, curl_off_t total_in, curl_off_t current_in,
                    curl_off_t total_out, curl_off_t current_out)
{
    (void)total_in; (void)current_in; (void)total_out; (void)current_out;
    return context && bare_request_cancelled(context);
}

bool bare_curl_configure(CURL *curl, const bare_curl_endpoint *config, const char *url,
                      const char *protocol, const bare_request *request)
{
    unsigned timeout = config->timeout_ms ? config->timeout_ms : 5000;
    if (request && bare_request_remaining_ms(request) < timeout)
        timeout = bare_request_remaining_ms(request);
    return timeout &&
        curl_easy_setopt(curl, CURLOPT_URL, url) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, protocol) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, (long)timeout) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, (long)timeout) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, progress) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, (void *)request) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L) == CURLE_OK &&
        (!config->ca_file || curl_easy_setopt(curl, CURLOPT_CAINFO, config->ca_file) == CURLE_OK) &&
        (!config->username || (curl_easy_setopt(curl, CURLOPT_USERNAME, config->username) == CURLE_OK &&
                              curl_easy_setopt(curl, CURLOPT_PASSWORD, config->password) == CURLE_OK));
}

bare_status bare_curl_result(CURLcode result, const bare_request *request)
{
    if (request && bare_request_cancelled(request)) return BARE_CANCELLED;
    if (result == CURLE_OPERATION_TIMEDOUT) return BARE_DEADLINE;
    return result == CURLE_OK ? BARE_OK : BARE_IO;
}

typedef struct {
    bare_blob_source source;
    bare_blob_sink sink;
    void *context;
    size_t remaining;
    bare_status status;
    char range[48], content_range[56]; /* Requested window and the reply prefix it requires. */
    bool range_matched;
} transfer_body;

static size_t upload_blob(char *bytes, size_t size, size_t count, void *context)
{
    transfer_body *transfer = context;
    if (size && count > SIZE_MAX / size) return CURL_READFUNC_ABORT;
    size_t capacity = size * count;
    if (capacity > transfer->remaining) capacity = transfer->remaining;
    if (!capacity) return 0;
    size_t length = 0;
    transfer->status = transfer->source(transfer->context, bytes, capacity, &length);
    if (transfer->status != BARE_OK) return CURL_READFUNC_ABORT;
    if (!length || length > capacity) {
        transfer->status = BARE_BAD_INPUT;
        return CURL_READFUNC_ABORT;
    }
    transfer->remaining -= length;
    return length;
}

static size_t download_blob(char *bytes, size_t size, size_t count, void *context)
{
    transfer_body *transfer = context;
    if (size && count > SIZE_MAX / size) return CURL_WRITEFUNC_ERROR;
    size_t length = size * count;
    if (*transfer->range && !transfer->range_matched) {
        transfer->status = BARE_BAD_INPUT;
        return CURL_WRITEFUNC_ERROR;
    }
    if (length > transfer->remaining) {
        transfer->status = BARE_TOO_LARGE;
        return CURL_WRITEFUNC_ERROR;
    }
    transfer->remaining -= length;
    if (transfer->sink) {
        transfer->status = transfer->sink(transfer->context, (bare_str){bytes, length});
        if (transfer->status != BARE_OK) return CURL_WRITEFUNC_ERROR;
    }
    return length;
}

static size_t range_header(char *bytes, size_t size, size_t count, void *context)
{
    transfer_body *transfer = context;
    size_t length = size * count, name = strlen("Content-Range:"), expected = strlen(transfer->content_range);
    if (length > name && !strncasecmp(bytes, "Content-Range:", name)) {
        const char *value = bytes + name;
        while (value < bytes + length && *value == ' ') ++value;
        transfer->range_matched = (size_t)(bytes + length - value) > expected &&
                                  !memcmp(value, transfer->content_range, expected);
    }
    return length;
}

static bare_status s3_transfer(const bare_s3_options *options, const bare_request *request,
                               bare_str key, transfer_body *transfer, bool remove)
{
    char url[1200], signature[100];
    int length = snprintf(url, sizeof(url), "%s/%.*s", options->connection.endpoint,
                          (int)key.len, key.data);
    if (length <= 0 || (size_t)length >= sizeof(url)) return BARE_INVALID;
    length = snprintf(signature, sizeof(signature), "aws:amz:%s:s3", options->region);
    if (length <= 0 || (size_t)length >= sizeof(signature)) return BARE_INVALID;
    CURL *curl = curl_easy_init();
    if (!curl) return BARE_INTERNAL;
    transfer_body discarded = {.remaining = 65536};
    bool ok = bare_curl_configure(curl, &options->connection, url, "https", request) &&
        curl_easy_setopt(curl, CURLOPT_AWS_SIGV4, signature) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, download_blob) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, transfer->source ? &discarded : transfer) == CURLE_OK;
    if (ok && transfer->source) {
        ok = curl_easy_setopt(curl, CURLOPT_UPLOAD, 1L) == CURLE_OK &&
             curl_easy_setopt(curl, CURLOPT_INFILESIZE_LARGE, (curl_off_t)transfer->remaining) == CURLE_OK &&
             curl_easy_setopt(curl, CURLOPT_READFUNCTION, upload_blob) == CURLE_OK &&
             curl_easy_setopt(curl, CURLOPT_READDATA, transfer) == CURLE_OK;
    }
    if (ok && remove) ok = curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "DELETE") == CURLE_OK;
    if (ok && *transfer->range) {
        ok = curl_easy_setopt(curl, CURLOPT_RANGE, transfer->range) == CURLE_OK &&
             curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, range_header) == CURLE_OK &&
             curl_easy_setopt(curl, CURLOPT_HEADERDATA, transfer) == CURLE_OK;
    }
    CURLcode result = ok ? curl_easy_perform(curl) : CURLE_FAILED_INIT;
    long status_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status_code);
    curl_easy_cleanup(curl);
    if (transfer->status != BARE_OK) return transfer->status;
    if (status_code == 404) return BARE_NOT_FOUND;
    if (status_code == 401 || status_code == 403) return BARE_FORBIDDEN;
    if (status_code == 416) return BARE_BAD_INPUT;
    if (result == CURLE_OK && *transfer->range && (status_code != 206 || transfer->remaining)) return BARE_IO;
    if (result == CURLE_OK && (status_code < 200 || status_code >= 300)) return BARE_IO;
    if (result == CURLE_OK && transfer->source && transfer->remaining) return BARE_IO;
    return bare_curl_result(result, request);
}

static bare_status s3_put(void *context, const bare_request *request, bare_str key,
                          size_t length, bare_blob_source source, void *input)
{
    transfer_body transfer = {.source = source, .context = input, .remaining = length};
    return s3_transfer(context, request, key, &transfer, false);
}

static bare_status s3_get(void *context, const bare_request *request, bare_str key,
                          bare_blob_sink sink, void *output)
{
    const bare_s3_options *options = context;
    transfer_body transfer = {.sink = sink, .context = output, .remaining = options->max_bytes};
    return s3_transfer(options, request, key, &transfer, false);
}

static bare_status s3_get_range(void *context, const bare_request *request, bare_str key, size_t offset,
                                size_t length, bare_blob_sink sink, void *output)
{
    transfer_body transfer = {.sink = sink, .context = output, .remaining = length};
    snprintf(transfer.range, sizeof(transfer.range), "%zu-%zu", offset, offset + length - 1);
    snprintf(transfer.content_range, sizeof(transfer.content_range), "bytes %s/", transfer.range);
    return s3_transfer(context, request, key, &transfer, false);
}

static bare_status s3_remove(void *context, const bare_request *request, bare_str key)
{
    transfer_body transfer = {.remaining = 65536};
    return s3_transfer(context, request, key, &transfer, true);
}

bare_status bare_curl_s3(const bare_s3_options *options, bare_blob_driver *driver)
{
    if (!driver) return BARE_INVALID;
    *driver = (bare_blob_driver){0};
    if (!options || !endpoint(&options->connection, "https://") ||
        !options->connection.username || !options->region || !options->max_bytes ||
        options->max_bytes > INT64_MAX || strlen(options->region) > 63 ||
        strspn(options->region, "0123456789abcdefghijklmnopqrstuvwxyz-") != strlen(options->region))
        return BARE_INVALID;
    *driver = (bare_blob_driver){.context = (void *)options, .put = s3_put, .get = s3_get,
        .max_bytes = options->max_bytes, .remove = s3_remove, .get_range = s3_get_range};
    return BARE_OK;
}

static bool smtp_configure(CURL *curl, const bare_curl_endpoint *config, const bare_request *request)
{
    const char *protocol = !strncmp(config->endpoint, "smtps://", 8) ? "smtps" : "smtp";
    return bare_curl_configure(curl, config, config->endpoint, protocol, request) &&
        curl_easy_setopt(curl, CURLOPT_USE_SSL, (long)CURLUSESSL_ALL) == CURLE_OK;
}

static bool smtp_endpoint(const bare_curl_endpoint *config)
{
    if (!endpoint(config, "smtp://") && !endpoint(config, "smtps://")) return false;
    const char *authority = strstr(config->endpoint, "://") + 3;
    const char *slash = strchr(authority, '/');
    return *authority && (!slash || (slash > authority && !slash[1]));
}

static bare_status smtp_buffer(void *context, bare_str bytes)
{
    return evbuffer_add(context, bytes.data, bytes.len) == 0 ? BARE_OK : BARE_INTERNAL;
}

static size_t smtp_read(char *bytes, size_t size, size_t count, void *context)
{
    if (size && count > SIZE_MAX / size) return CURL_READFUNC_ABORT;
    int length = evbuffer_remove(context, bytes, size * count);
    return length < 0 ? CURL_READFUNC_ABORT : (size_t)length;
}

static bare_status smtp_send(void *context, const bare_request *request, const bare_mail *mail)
{
    const bare_curl_endpoint *config = context;
    if (!bare_mail_address(mail->from) || !bare_mail_address(mail->to)) return BARE_BAD_INPUT;
    struct evbuffer *message = evbuffer_new();
    if (!message) return BARE_INTERNAL;
    bare_status status = bare_mail_write(mail, smtp_buffer, message);
    CURL *curl = status == BARE_OK ? curl_easy_init() : NULL;
    if (curl) {
        char from[255] = {0}, to[255] = {0};
        memcpy(from, mail->from.data, mail->from.len);
        memcpy(to, mail->to.data, mail->to.len);
        struct curl_slist *recipients = curl_slist_append(NULL, to);
        bool ok = recipients && smtp_configure(curl, config, request) &&
            curl_easy_setopt(curl, CURLOPT_MAIL_FROM, from) == CURLE_OK &&
            curl_easy_setopt(curl, CURLOPT_MAIL_RCPT, recipients) == CURLE_OK &&
            curl_easy_setopt(curl, CURLOPT_UPLOAD, 1L) == CURLE_OK &&
            curl_easy_setopt(curl, CURLOPT_READFUNCTION, smtp_read) == CURLE_OK &&
            curl_easy_setopt(curl, CURLOPT_READDATA, message) == CURLE_OK &&
            curl_easy_setopt(curl, CURLOPT_INFILESIZE_LARGE, (curl_off_t)evbuffer_get_length(message)) == CURLE_OK;
        status = bare_curl_result(ok ? curl_easy_perform(curl) : CURLE_FAILED_INIT, request);
        curl_easy_cleanup(curl);
        curl_slist_free_all(recipients);
    } else if (status == BARE_OK) {
        status = BARE_INTERNAL;
    }
    evbuffer_free(message);
    return status;
}

bare_status bare_curl_smtp(const bare_curl_endpoint *config, bare_mail_driver *driver)
{
    if (!driver) return BARE_INVALID;
    *driver = (bare_mail_driver){0};
    if (!smtp_endpoint(config)) return BARE_INVALID;
    *driver = (bare_mail_driver){(void *)config, smtp_send};
    return BARE_OK;
}

bare_status bare_curl_smtp_check(const bare_curl_endpoint *config)
{
    if (!smtp_endpoint(config)) return BARE_INVALID;
    CURL *curl = curl_easy_init();
    if (!curl) return BARE_INTERNAL;
    bool ok = smtp_configure(curl, config, NULL) &&
        curl_easy_setopt(curl, CURLOPT_NOBODY, 1L) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "NOOP") == CURLE_OK;
    CURLcode result = ok ? curl_easy_perform(curl) : CURLE_FAILED_INIT;
    curl_easy_cleanup(curl);
    return bare_curl_result(result, NULL);
}

static bool header(struct curl_slist **list, const char *name, bare_str value)
{
    char bytes[300];
    int length = snprintf(bytes, sizeof(bytes), "%s: %.*s", name, (int)value.len, value.data);
    if (length <= 0 || (size_t)length >= sizeof(bytes)) return false;
    struct curl_slist *next = curl_slist_append(*list, bytes);
    if (!next) return false;
    *list = next;
    return true;
}

static bare_status webhook_post(void *context, const bare_webhook_delivery *event)
{
    if (!event || !event->id.data || event->id.len != 64 || !event->topic.data ||
        !event->topic.len || event->topic.len > 64 || !event->signature.data ||
        event->signature.len != 64 || !event->body.data || event->body.len > 3900)
        return BARE_INVALID;
    const bare_curl_endpoint *config = context;
    CURL *curl = curl_easy_init();
    if (!curl) return BARE_INTERNAL;
    char timestamp[24], signature[68] = "v1=";
    snprintf(timestamp, sizeof(timestamp), "%" PRId64, event->timestamp);
    memcpy(signature + 3, event->signature.data, event->signature.len);
    struct curl_slist *headers = NULL;
    transfer_body discarded = {.remaining = 65536};
    bool ok = header(&headers, "Content-Type", BARE_STR("application/json")) &&
        header(&headers, "Bare-Delivery-Id", event->id) &&
        header(&headers, "Bare-Topic", event->topic) &&
        header(&headers, "Bare-Timestamp", (bare_str){timestamp, strlen(timestamp)}) &&
        header(&headers, "Bare-Signature", (bare_str){signature, sizeof(signature) - 1}) &&
        bare_curl_configure(curl, config, config->endpoint, "https", NULL) &&
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, event->body.data) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)event->body.len) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, download_blob) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &discarded) == CURLE_OK;
    CURLcode result = ok ? curl_easy_perform(curl) : CURLE_FAILED_INIT;
    long http = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http);
    curl_easy_cleanup(curl);
    curl_slist_free_all(headers);
    if (discarded.status != BARE_OK) return discarded.status;
    if (result == CURLE_OK && (http < 200 || http >= 300)) return BARE_IO;
    return bare_curl_result(result, NULL);
}

bare_status bare_curl_webhook(const bare_curl_endpoint *config, bare_webhook_driver *driver)
{
    if (!driver) return BARE_INVALID;
    *driver = (bare_webhook_driver){0};
    if (!endpoint(config, "https://") || config->username) return BARE_INVALID;
    *driver = (bare_webhook_driver){.context = (void *)config, .send = webhook_post};
    return BARE_OK;
}

typedef struct { char bytes[8192]; size_t length; } collector_response;

static bare_status collector_read(void *context, bare_str bytes)
{
    collector_response *response = context;
    if (bytes.len > sizeof(response->bytes) - response->length) return BARE_TOO_LARGE;
    memcpy(response->bytes + response->length, bytes.data, bytes.len);
    response->length += bytes.len;
    return BARE_OK;
}

static bare_status export_otlp(void *context, const bare_span_record *spans, size_t count)
{
    const bare_otlp_options *options = context;
    size_t length;
    char *json = bare_otlp_json(options->service_name, spans, count, &length);
    CURL *curl = json ? curl_easy_init() : NULL;
    if (!curl) {
        free(json);
        return BARE_INTERNAL;
    }
    bool tls = !strncmp(options->endpoint, "https://", 8);
    const bare_curl_endpoint config = {.endpoint = options->endpoint, .ca_file = options->ca_file,
        .timeout_ms = options->timeout_ms ? options->timeout_ms : 2000};
    collector_response response;
    response.length = 0;
    transfer_body reply = {.remaining = sizeof(response.bytes), .sink = collector_read, .context = &response};
    struct curl_slist *headers = NULL;
    bool ok = header(&headers, "Content-Type", BARE_STR("application/json")) &&
        bare_curl_configure(curl, &config, options->endpoint, tls ? "https" : "http", NULL) &&
        (!options->bearer_token ||
         (curl_easy_setopt(curl, CURLOPT_HTTPAUTH, (long)CURLAUTH_BEARER) == CURLE_OK &&
          curl_easy_setopt(curl, CURLOPT_XOAUTH2_BEARER, options->bearer_token) == CURLE_OK)) &&
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, json) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)length) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, download_blob) == CURLE_OK &&
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &reply) == CURLE_OK;
    CURLcode result = ok ? curl_easy_perform(curl) : CURLE_FAILED_INIT;
    long http = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http);
    curl_easy_cleanup(curl);
    curl_slist_free_all(headers);
    free(json);
    if (reply.status != BARE_OK) return reply.status;
    if (result == CURLE_OK && (http != 200 || !bare_otlp_success((bare_str){response.bytes, response.length})))
        return BARE_IO;
    return bare_curl_result(result, NULL);
}

bare_status bare_otlp_open(const bare_otlp_options *options, bare_tracer **out)
{
    if (!out) return BARE_INVALID;
    *out = NULL;
    if (!options || !options->endpoint || !options->service_name || !*options->service_name ||
        strlen(options->service_name) > 96 || options->timeout_ms > 5000 ||
        strspn(options->service_name, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-") !=
            strlen(options->service_name)) return BARE_INVALID;
    bool tls = !strncmp(options->endpoint, "https://", 8);
    if (!tls && strncmp(options->endpoint, "http://127.0.0.1:", 17) &&
        strncmp(options->endpoint, "http://127.0.0.1/", 17)) return BARE_INVALID;
    if (options->bearer_token && (!tls || !*options->bearer_token || strlen(options->bearer_token) > 256 ||
        strspn(options->bearer_token, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~+/=") !=
            strlen(options->bearer_token))) return BARE_INVALID;
    const bare_curl_endpoint config = {.endpoint = options->endpoint};
    if (!endpoint(&config, tls ? "https://" : "http://")) return BARE_INVALID;
    return bare_tracer_open(&(bare_tracer_options){.export = export_otlp, .context = (void *)options,
        .sample_basis_points = options->sample_basis_points, .capacity = options->capacity}, out);
}

bare_status bare_curl_init(void)
{
    return curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK ? BARE_OK : BARE_INTERNAL;
}

void bare_curl_cleanup(void)
{
    curl_global_cleanup();
}

const char *bare_curl_version(void)
{
    const curl_version_info_data *version = curl_version_info(CURLVERSION_NOW);
    return version ? version->version : NULL;
}
