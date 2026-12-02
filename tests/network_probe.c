#include "bare_drivers.h"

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
    return status == BARE_OK && payload.len ? BARE_CONFLICT : status;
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

int main(int argc, char **argv)
{
    if (argc != 2 || curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) return 2;
    bare_status status = !strcmp(argv[1], "s3") ? s3() : !strcmp(argv[1], "smtp") ? smtp() : BARE_INVALID;
    curl_global_cleanup();
    if (status != BARE_OK) fprintf(stderr, "network probe status %d\n", status);
    return status == BARE_OK ? 0 : 1;
}
