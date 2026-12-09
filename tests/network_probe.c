#include "bare_drivers.h"
#include "bare_http_client.h"

#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

static bare_status smtp(void)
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
    return bare_mail_send(&driver, NULL, &(bare_mail){.from = {from, strlen(from)}, .to = {to, strlen(to)},
        .subject = BARE_STR("bare driver fixture"), .body = BARE_STR("mail fixture content\n")});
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

int main(int argc, char **argv)
{
    if (argc != 2 || curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) return 2;
    bare_status status = !strcmp(argv[1], "s3") ? s3() : !strcmp(argv[1], "smtp") ? smtp() :
        !strcmp(argv[1], "http") ? http() : BARE_INVALID;
    curl_global_cleanup();
    if (status != BARE_OK) fprintf(stderr, "network probe status %d\n", status);
    return status == BARE_OK ? 0 : 1;
}
