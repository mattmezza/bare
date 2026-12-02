---
description: Apply bounded rate limits after authentication using verified user, API credential or workspace attributes.
---

# Per-actor rate limits

Choose a bucket that matches the operation. A user behind an office proxy can have their own account limit. A workspace-wide limit caps the work that a whole tenant can start. Use a separate edge or peer limit for login, unauthenticated traffic and upload reception. Actor limits run after authentication.

For the team starter, apply migrations and set the following before starting the server.

```sh
export BARE_ACTOR_REQUESTS=120
export BARE_ACTOR_WINDOW=60
export BARE_ACTOR_SCOPE=account
./build/app migrate apply
./build/app serve
```

Scope `account` combines credentials for one account. Scope `credential` separates verified API tokens and uses account IDs for browser sessions. Scope `workspace` uses the validated API token scope or authorized browser workspace and falls back to the account on browser routes without a workspace. Public routes and the separate metrics credential bypass this policy.

The limit starts a fixed window with the first request for each key. A full window returns 429 with `Retry-After` rounded up to seconds. The starter holds up to 2,048 simultaneous keys and rejects new keys while capacity is exhausted. Set `BARE_ACTOR_SHARED=1` to share windows between processes on the same host via the migrated SQLite database. Use the same settings across those processes. Every shared decision takes a short SQLite writer transaction. The default in-memory mode avoids that write and resets on restart. A request that fails authentication never consumes a verified actor's window.

To add a policy in C, open a `bare_rate_limiter` with a verified key callback, then install `bare_rate_limit(limiter)` on `bare_app.authorized` or a protected route. A native caller can use `bare_rate_take()`. Keep the limiter, callbacks, and optional database alive through server shutdown. Run `bare test` for the same-host shared ledger and principal separation. [Public middleware API](../include/bare_middleware.h) · [Starter policy](../starters/team/rate.c)
