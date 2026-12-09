---
description: Apply bounded rate limits after authentication using verified user, API credential or workspace attributes.
---

# Per-actor rate limits

Choose a bucket that matches the operation. A user behind an office proxy can have their own account limit. A workspace-wide limit caps the work that a whole tenant can start. Use a separate edge or peer limit for login, unauthenticated traffic and upload reception. Actor limits run after authentication.

## Add a limit after authentication

Open a limiter once at startup. Its key callback, `verified_user_key` here, reads an identifier from the authenticated actor. It returns a short borrowed string that stays valid during the layer call.

```c
bare_rate_limiter *limiter;
bare_status status = bare_rate_open(&(bare_rate_options){
    .requests = 120, .window_ms = 60000, .capacity = 2048,
    .key = verified_user_key,
}, &limiter);
```

After a successful open, set `app.authorized = bare_rate_limit(limiter)` or install the layer on specific protected routes. Keep the limiter alive until the server has stopped. A trusted native caller can use `bare_rate_take()` directly.

The first admitted request opens a fixed window for a key. A full window returns HTTP 429 and a `Retry-After` value in seconds. New keys are rejected when the bounded key table is full. An authentication failure never consumes a verified actor's window.

## Limit sign-in attempts by client address

Before authentication, the only key is the network address. The default key, `bare_request_client_ip()`, is the immediate peer. Behind Caddy or nginx every request comes from the proxy, so one bucket would cover all visitors. List the proxy in the server's `trusted_proxies` option and bare reads the client from `X-Forwarded-For`. [Configure the proxy](deployment.md#client-addresses-behind-a-proxy)

```c
bare_rate_limiter *sign_in;
bare_status status = bare_rate_open(&(bare_rate_options){
    .requests = 10, .window_ms = 60000, .capacity = 4096,
}, &sign_in);
```

Attach `bare_rate_limit(sign_in)` as a layer on the sign-in route. A handler that keeps its own counters can call `bare_request_client_ip()` directly.

## Share a window across same-host processes

The default in-memory mode resets on restart. To share windows, use the migrated SQLite rate ledger. Pass `.shared` and a stable `.bucket` to `bare_rate_open()`, and use identical limits on each process for that bucket. Each shared decision runs a short write transaction.

[Public middleware API](../include/bare_middleware.h) · [Configure account, credential or workspace limits](team-operations.md#configure-actor-limits)
