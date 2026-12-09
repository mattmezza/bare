# Call a provider from a handler or job

Start with [the compiling client example](../../../examples/http-client/main.c). Run `make http-client-example` from the framework checkout to send a request through an in-process fixture. Use the same `bare_http_send()` call for the real provider by injecting the client from `bare_curl_http()`. Build with `NETWORK=1` and configure a trusted HTTPS origin, deadline and body limit.

Pass the active request for cancellation or `NULL` from a job. Inspect the HTTP status on `BARE_OK`. A provider's 429 or 500 is a response. The caller owns the body and optional response-header buffers. Keep provider calls outside write transactions and put retryable side effects in durable jobs with an idempotency key.

Use the [HTTPS client guide](../../../docs/http-client.md) for configuration and the [local TLS fixture](../../../tools/tls_smoke.py) for real requests, certificate checks, redirects, limits and timeouts.

For a URL a user supplied, such as a link preview or webhook endpoint, call `bare_public_fetch()` from a job or worker task. It refuses non-public addresses at connect time, rechecks each redirect, bounds bytes and time, and returns the final URL and content type. Use `.allow_private` only in loopback tests. Sign the request with `bare_webhook_sign()` when the receiver expects Slack v0 or HMAC headers. [Guide](../../../docs/http-client.md#fetch-a-user-supplied-url)
