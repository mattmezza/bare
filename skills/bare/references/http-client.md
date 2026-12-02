# Call a provider from a handler or job

Start with [the compiling client example](../../../examples/http-client/main.c). Run `make http-client-example` from the framework checkout to send a request through an in-process fixture. Use the same `bare_http_send()` call for the real provider by injecting the client from `bare_curl_http()`. Build with `NETWORK=1` and configure a trusted HTTPS origin, deadline and body limit.

Pass the active request for cancellation or `NULL` from a job. Inspect the HTTP status on `BARE_OK`. A provider's 429 or 500 is a response. The caller owns the body and optional response-header buffers. Keep provider calls outside write transactions and put retryable side effects in durable jobs with an idempotency key.

Use the [HTTPS client guide](../../../docs/http-client.md) for configuration and the [local TLS fixture](../../../tools/tls_smoke.py) for real requests, certificate checks, redirects, limits and timeouts.
