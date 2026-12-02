#include "bare_drivers.h"
#include "bare_http_client.h"

#include <stdio.h>
#include <string.h>

static bare_status provider_fixture(void *context, const bare_request *request, const bare_http_call *call,
                                    bare_http_buffers buffers, bare_http_result *out)
{
    (void)context;
    (void)request;
    if (call->method != BARE_GET || strcmp(call->target, "/v1/status")) return BARE_INVALID;
    const bare_str body = BARE_STR("{\"status\":\"available\"}\n");
    if (body.len > buffers.body_capacity) return BARE_TOO_LARGE;
    memcpy(buffers.body, body.data, body.len);
    *out = (bare_http_result){.status = 200, .body = {buffers.body, body.len}};
    return BARE_OK;
}

static int show_status(const bare_http_client *client)
{
    const bare_header headers[] = {{"Accept", "application/json"}};
    const bare_http_call call = {.method = BARE_GET, .target = "/v1/status",
        .headers = headers, .header_count = 1};
    char body[4096];
    bare_http_result result;
    bare_status status = bare_http_send(client, NULL, &call,
        (bare_http_buffers){.body = body, .body_capacity = sizeof(body)}, &result);
    if (status != BARE_OK) {
        fprintf(stderr, "Transfer failed with bare status %d\n", status);
        return 1;
    }
    printf("HTTP %d\n", result.status);
    if (result.body.len) fwrite(result.body.data, 1, result.body.len, stdout);
    return result.status < 300 ? 0 : 1;
}

int main(int argc, char **argv)
{
    bare_http_client client = {.send = provider_fixture};
    if (argc == 1) return show_status(&client);
    if (argc != 2) {
        fputs("Usage: http-client-example [https://provider.example]\n", stderr);
        return 2;
    }
    if (bare_curl_init() != BARE_OK) {
        fputs("Build with NETWORK=1 to enable verified HTTPS.\n", stderr);
        return 2;
    }
    const bare_http_options options = {.origin = argv[1], .timeout_ms = 2000, .max_response = 4096};
    int result = 2;
    if (bare_curl_http(&options, &client) == BARE_OK) result = show_status(&client);
    else fputs("Expected an HTTPS origin without a path.\n", stderr);
    bare_curl_cleanup();
    return result;
}
