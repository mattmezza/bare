#include "bare_drivers.h"
#include "bare_http_client.h"
#include "bare_webhook.h"

#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static bare_status send_bytes(void *context, char *bytes, size_t capacity, size_t *read)
{
    bare_str *payload = context;
    *read = payload->len > capacity ? capacity : payload->len;
    memcpy(bytes, payload->data, *read);
    payload->len -= *read;
    payload->data += *read;
    return BARE_OK;
}

static bare_status verify_bytes(void *context, bare_str bytes)
{
    bare_str *expected = context;
    if (bytes.len > expected->len || memcmp(bytes.data, expected->data, bytes.len))
        return BARE_CONFLICT;
    expected->len -= bytes.len;
    expected->data += bytes.len;
    return BARE_OK;
}

static bare_status s3(void)
{
    const char *region = getenv("BARE_TEST_S3_REGION");
    const char *object = getenv("BARE_TEST_S3_KEY");
    const bare_s3_options options = {.connection = {.endpoint = getenv("BARE_TEST_S3"),
        .username = getenv("BARE_TEST_USER"), .password = getenv("BARE_TEST_PASSWORD"),
        .ca_file = getenv("BARE_TEST_CA")}, .region = region && *region ? region : "us-east-1", .max_bytes = 1024};
    bare_blob_driver driver;
    bare_status status = bare_curl_s3(&options, &driver);
    bare_str payload = BARE_STR("bare fixture bytes\n");
    bare_str key = object && *object ? (bare_str){object, strlen(object)} : BARE_STR("bare-driver-probe");
    if (status == BARE_OK)
        status = bare_blob_put(&driver, NULL, key, payload.len, send_bytes, &payload);
    payload = BARE_STR("bare fixture bytes\n");
    if (status == BARE_OK) status = bare_blob_get(&driver, NULL, key, verify_bytes, &payload);
    if (status == BARE_OK && payload.len) return BARE_CONFLICT;
    payload = BARE_STR("fixture");
    if (status == BARE_OK) status = bare_blob_get_range(&driver, NULL, key, 5, 7, verify_bytes, &payload);
    if (status == BARE_OK && payload.len) return BARE_CONFLICT;
    payload = BARE_STR("bytes\n");
    if (status == BARE_OK &&
        (bare_blob_get_range(&driver, NULL, key, 13, 10, verify_bytes, &payload) != BARE_BAD_INPUT ||
         bare_blob_get_range(&driver, NULL, key, 40, 1, verify_bytes, &payload) != BARE_BAD_INPUT))
        return BARE_CONFLICT;
    return status;
}

static bare_status smtp(bool inline_images)
{
    const bare_curl_endpoint options = {.endpoint = getenv("BARE_TEST_SMTP"),
        .username = getenv("BARE_TEST_USER"), .password = getenv("BARE_TEST_PASSWORD"),
        .ca_file = getenv("BARE_TEST_CA")};
    bare_mail_driver driver;
    bare_status status = bare_curl_smtp(&options, &driver);
    if (status != BARE_OK) return status;
    const char *from = getenv("BARE_TEST_FROM");
    const char *to = getenv("BARE_TEST_TO");
    if (!from || !to) return BARE_INVALID;
    bare_mail message = {.from = {from, strlen(from)}, .to = {to, strlen(to)},
        .subject = BARE_STR("bare driver fixture"), .body = BARE_STR("mail fixture content\n")};
    if (!inline_images) return bare_mail_send(&driver, NULL, &message);

    const size_t primary_size = 1024 * 1024, small_size = 8 * 1024;
    unsigned char *bytes = malloc(primary_size + small_size + 1);
    if (!bytes) return BARE_INTERNAL;
    for (size_t i = 0; i < primary_size + small_size + 1; ++i) bytes[i] = (unsigned char)i;
    bare_mail_inline parts[] = {
        {.content_id = BARE_STR("logo@example.test"), .content_type = BARE_STR("image/png"),
         .data = {(const char *)bytes, primary_size}},
        {.content_id = BARE_STR("banner@example.test"), .content_type = BARE_STR("image/jpeg"),
         .data = {(const char *)bytes + primary_size, small_size + 1}},
    };
    message.html = BARE_STR("<img src=\"cid:logo@example.test\"><img src=\"cid:banner@example.test\">");
    message.inline_parts = parts;
    message.inline_count = 2;
    status = driver.send(driver.context, NULL, &message);
    if (status == BARE_TOO_LARGE) {
        parts[1].data.len = small_size;
        status = bare_mail_send(&driver, NULL, &message);
    } else {
        status = BARE_CONFLICT;
    }
    free(bytes);
    return status;
}

static bare_status http(void)
{
    bare_http_options options = {.origin = getenv("BARE_TEST_HTTP"), .ca_file = getenv("BARE_TEST_CA"),
        .timeout_ms = 2000, .max_response = 24};
    bare_http_client client;
    bare_status status = bare_curl_http(&options, &client);
    if (status != BARE_OK) return status;
    char body[64], headers[512];
    const bare_header request_headers[] = {{"Content-Type", "application/octet-stream"}, {"X-Fixture", "yes"}};
    bare_http_call call = {.method = BARE_PATCH, .target = "/v1/data?q=a%2Bb",
        .body = BARE_STR("a\0b"), .headers = request_headers, .header_count = 2};
    bare_http_buffers buffers = {.body = body, .body_capacity = sizeof(body),
        .headers = headers, .headers_capacity = sizeof(headers)};
    bare_http_result result;
    status = bare_http_send(&client, NULL, &call, buffers, &result);
    if (status != BARE_OK) return status;
    bare_str retry = bare_http_response_header(&result, "retry-after");
    if (result.status != 429 || result.body.len != 3 || memcmp(result.body.data, "a\0b", 3) ||
        retry.len != 1 || retry.data[0] != '2') return BARE_CONFLICT;
    call = (bare_http_call){.method = BARE_GET, .target = "/redirect"};
    status = bare_http_send(&client, NULL, &call, buffers, &result);
    if (status != BARE_OK || result.status != 302) return BARE_CONFLICT;
    call.target = "/large";
    status = bare_http_send(&client, NULL, &call, buffers, &result);
    if (status != BARE_TOO_LARGE || result.status != 0 || result.body.data) return BARE_CONFLICT;
    call.target = "/headers";
    status = bare_http_send(&client, NULL, &call, (bare_http_buffers){0}, &result);
    if (status != BARE_TOO_LARGE || result.status != 0) return BARE_CONFLICT;
    call = (bare_http_call){.method = BARE_HEAD, .target = "/large"};
    status = bare_http_send(&client, NULL, &call, (bare_http_buffers){0}, &result);
    if (status != BARE_OK || result.status != 200 || result.body.len) return BARE_CONFLICT;
    options.timeout_ms = 100;
    call = (bare_http_call){.method = BARE_GET, .target = "/slow"};
    status = bare_http_send(&client, NULL, &call, buffers, &result);
    return status == BARE_DEADLINE && result.status == 0 ? BARE_OK : BARE_CONFLICT;
}

static bare_status fetch(const char *base, const char *path, bare_public_request request, bare_public_response *out)
{
    char url[256];
    snprintf(url, sizeof(url), "%s%s", base, path);
    request.url = url;
    if (!request.method) request.method = BARE_GET;
    return bare_public_fetch(&request, out);
}

static bare_status public_fetch(void)
{
    const char *http = getenv("BARE_TEST_PUBLIC_HTTP"), *https = getenv("BARE_TEST_PUBLIC_HTTPS");
    if (!http || !https) return BARE_INVALID;
    char body[64];
    const bare_public_request local = {.buffer = body, .max_bytes = sizeof(body), .allow_private = true,
        .any_port = true, .max_redirects = 2, .timeout_ms = 2000, .user_agent = "bare probe",
        .ca_file = getenv("BARE_TEST_CA")};
    bare_public_response out;
    bare_public_request request = local;
    request.allow_private = false;
    if (fetch(http, "/page", request, &out) != BARE_FORBIDDEN || out.status) return BARE_CONFLICT;
    static const char *const refused[] = {"http://10.1.2.3/", "http://100.64.0.1/", "http://169.254.169.254/",
        "http://172.16.0.1/", "http://192.168.1.1/", "http://198.18.0.1/", "http://203.0.113.9/",
        "http://224.0.0.1/", "http://0.0.0.0/", "http://[::1]/", "http://[::ffff:127.0.0.1]/", "http://[fd00::1]/",
        "http://[fe80::1]/", "http://[2001:db8::1]/", "http://[64:ff9b::7f00:1]/", "http://[2002:7f00:1::1]/"};
    for (size_t i = 0; i < sizeof(refused) / sizeof(*refused); ++i) {
        if (bare_public_fetch(&(bare_public_request){.method = BARE_GET, .url = refused[i], .buffer = body,
                .max_bytes = sizeof(body)}, &out) != BARE_FORBIDDEN) return BARE_CONFLICT;
    }
    request = local;
    request.any_port = false;
    if (fetch(http, "/page", request, &out) != BARE_FORBIDDEN) return BARE_CONFLICT;
    request = local;
    request.require_https = true;
    if (fetch(http, "/page", request, &out) != BARE_FORBIDDEN) return BARE_CONFLICT;
    if (fetch(https, "/redirect", request, &out) != BARE_OK || out.status != 200 ||
        out.body.len != 4 || memcmp(out.body.data, "page", 4) ||
        strcmp(out.content_type, "text/html; charset=utf-8") || !strstr(out.url, "/page")) return BARE_CONFLICT;
    if (fetch(https, "/to-http", request, &out) != BARE_FORBIDDEN) return BARE_CONFLICT;
    if (fetch(http, "/redirect", local, &out) != BARE_OK || out.status != 200) return BARE_CONFLICT;
    if (fetch(http, "/loop", local, &out) != BARE_OK || out.status != 302 || !strstr(out.url, "/loop")) return BARE_CONFLICT;
    if (fetch(http, "/to-ftp", local, &out) != BARE_FORBIDDEN) return BARE_CONFLICT;
    if (fetch(http, "/to-credentials", local, &out) != BARE_OK || out.status != 200 || strstr(out.url, "secret"))
        return BARE_CONFLICT;
    if (bare_public_fetch(&(bare_public_request){.method = BARE_GET, .url = "http://user:secret@127.0.0.1/",
            .buffer = body, .max_bytes = sizeof(body)}, &out) != BARE_FORBIDDEN) return BARE_CONFLICT;
    if (fetch(http, "/to-loopback", (bare_public_request){.buffer = body, .max_bytes = sizeof(body),
            .any_port = true, .allow_private = true, .max_redirects = 1}, &out) != BARE_OK || out.status != 200)
        return BARE_CONFLICT;
    if (fetch(http, "/large", local, &out) != BARE_TOO_LARGE || out.body.data) return BARE_CONFLICT;
    request = local;
    request.truncate = true;
    if (fetch(http, "/large", request, &out) != BARE_OK || !out.truncated || out.body.len != sizeof(body) ||
        out.body.data[0] != 'A') return BARE_CONFLICT;
    const bare_header headers[] = {{"Content-Type", "application/json"}, {"X-Signature", "v0=fixture"}};
    request = local;
    request.method = BARE_POST;
    request.headers = headers;
    request.header_count = 2;
    request.body = BARE_STR("{\"ok\":true}");
    if (fetch(http, "/hook", request, &out) != BARE_OK || out.status != 201 || out.body.len != 11 ||
        memcmp(out.body.data, "{\"ok\":true}", 11)) return BARE_CONFLICT;
    if (fetch(http, "/redirect", request, &out) != BARE_OK || out.status != 302) return BARE_CONFLICT;
    request = local;
    request.timeout_ms = 100;
    return fetch(http, "/slow", request, &out) == BARE_DEADLINE ? BARE_OK : BARE_CONFLICT;
}

static bare_status webhook(void)
{
    const char *http = getenv("BARE_TEST_PUBLIC_HTTP"), *https = getenv("BARE_TEST_PUBLIC_HTTPS");
    if (!http || !https) return BARE_INVALID;
    bare_webhook_fetch_options options = {.ca_file = getenv("BARE_TEST_CA"), .any_port = true,
        .allow_private = true, .timeout_ms = 2000};
    bare_webhook_transport transport;
    bare_webhook_headers signed_headers;
    bare_str body = BARE_STR("{\"text\":\"probe\"}");
    if (bare_webhook_public_transport(&options, &transport) != BARE_OK ||
        bare_webhook_sign(&(bare_webhook_signer){.sign = bare_webhook_sign_slack}, &(bare_webhook_message){
            .body = body, .secret = BARE_STR("local-webhook-fixture-only-0123456789"),
            .timestamp = (int64_t)time(NULL)}, &signed_headers) != BARE_OK) return BARE_CONFLICT;
    bare_header headers[5] = {{"Content-Type", "application/json"}};
    memcpy(headers + 1, signed_headers.items, signed_headers.count * sizeof(*headers));
    char url[256];
    snprintf(url, sizeof(url), "%s/slack", https);
    bare_webhook_post post = {.url = url, .headers = headers, .header_count = signed_headers.count + 1, .body = body};
    int status = 0;
    if (transport.post(transport.context, &post, &status) != BARE_OK || status != 202) return BARE_CONFLICT;
    snprintf(url, sizeof(url), "%s/slack", http);
    if (transport.post(transport.context, &post, &status) != BARE_FORBIDDEN || status) return BARE_CONFLICT;
    options.allow_http = true;
    if (transport.post(transport.context, &post, &status) != BARE_OK || status != 202) return BARE_CONFLICT;
    options.allow_private = false;
    return transport.post(transport.context, &post, &status) == BARE_FORBIDDEN ? BARE_OK : BARE_CONFLICT;
}

int main(int argc, char **argv)
{
    if (argc != 2 || curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) return 2;
    bare_status status = !strcmp(argv[1], "s3") ? s3() : !strcmp(argv[1], "smtp") ? smtp(false) :
        !strcmp(argv[1], "smtp-inline") ? smtp(true) :
        !strcmp(argv[1], "http") ? http() : !strcmp(argv[1], "public") ? public_fetch() :
        !strcmp(argv[1], "webhook") ? webhook() : BARE_INVALID;
    curl_global_cleanup();
    if (status != BARE_OK) fprintf(stderr, "network probe status %d\n", status);
    return status == BARE_OK ? 0 : 1;
}
