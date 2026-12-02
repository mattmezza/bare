---
description: Call a verified HTTPS provider from a handler or job and test the same app code with an injected fixture.
---

# Call an HTTPS service

Use the HTTP client when an app needs an upstream API. Configure the provider once, then send an HTTP method, a path and any headers or body required by that provider. The transport reports whether an HTTP response arrived. Your app decides what the response means.

## Try the client without credentials

Run this from the bare checkout.

```sh
make http-client-example
```

The example sends `GET /v1/status` through an in-process fixture and prints `HTTP 200` and a JSON response. Use the same pattern to model a provider outage or a 429 in an app test. [Compiling example](../examples/http-client/main.c)

## Configure a provider

Build with `NETWORK=1` to enable the verified libcurl driver. Call `bare_curl_init()` before starting threads unless your host already initializes libcurl. Configure a trusted HTTPS origin and retain the options in app state for as long as the client can run.

```c
const bare_http_options provider = {
    .origin = "https://provider.example",
    .timeout_ms = 2000,
    .max_response = 4096,
};
bare_http_client client;
bare_status status = bare_curl_http(&provider, &client);
```

Include `bare_http_client.h` for the client and `bare_drivers.h` for the shared libcurl lifecycle. A private staging origin can use `.ca_file`. The default uses the libcurl build's system CA bundle path. Set the origin from trusted configuration, then use an application-defined path and encode any request-derived parts. The client verifies the certificate and hostname and returns redirects for the app to inspect. After all calls finish and the host has joined its workers, call `bare_curl_cleanup()` if the host owns initialization through bare. [Public API](../include/bare_http_client.h) · [TLS deployment](deployment.md)

## Send a request

```c
const bare_header headers[] = {{"Accept", "application/json"}};
const bare_http_call call = {.method = BARE_GET, .target = "/v1/status",
    .headers = headers, .header_count = 1};
char body[4096], response_headers[1024];
bare_http_result result;
bare_status status = bare_http_send(&client, request, &call, (bare_http_buffers){
    .body = body, .body_capacity = sizeof(body),
    .headers = response_headers, .headers_capacity = sizeof(response_headers),
}, &result);
```

Pass the active request to share its remaining deadline and cancellation. Pass `NULL` in a job. Make the call on a worker or host thread outside a SQLite write transaction. Prefer a job for slow integrations or work that survives a provider outage.

| Result | How to handle it |
| --- | --- |
| `BARE_OK` and a 2xx HTTP status | Use `result.body` and its length. |
| `BARE_OK` and a 3xx, 4xx or 5xx HTTP status | Apply your provider's contract. Read headers such as `Retry-After` with `bare_http_response_header()`. |
| `BARE_DEADLINE`, `BARE_CANCELLED`, `BARE_IO` or `BARE_TOO_LARGE` | Handle a transport or size failure. The call publishes no result. |

To send JSON, set `.body` and add `Content-Type: application/json`. Supply an `Authorization` header from runtime credentials if needed. Use the byte length when handling a response. It borrows your buffer and may include NUL bytes. Leave out the header buffer if you only need the status and body. The driver has a 32 KiB received header budget, and the body uses the smaller of the caller's capacity and configured response limit.

### Decide how to retry

The client makes a synchronous transfer with no application retry policy or connection pool. If a timeout occurs after a POST, the upstream may have received it. Use the provider's idempotency mechanism and the [durable job queue](jobs.md) when a write should be retried. For live verification against a local CA, run the [network fixture](deployment.md#optional-direct-https-and-external-drivers). [Verified HTTPS tests](../tools/tls_smoke.py)
