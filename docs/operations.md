# Operator console and diagnostics

The team starter includes an opt-in console at `/admin`. Its overview shows workspace and user counts, job backlog and failures, current socket and queue pressure, and recent requests. The Requests and Jobs views can refresh in place. SQLite holds operator grants independently from workspace ownership.

![The operator console shows workspace, user and job totals above a table of recent request timings.](assets/operator-console.png)

Apply migrations, grant a specific existing user, then start the app with the console enabled.

```sh
./build/app migrate apply
./build/app admin grant 1
BARE_ADMIN=1 ./build/app serve
```

Sign in with that user's browser account and visit `/admin`. Revoke the grant with `./build/app admin revoke 1`. The next request reads the updated grant. API-only builds omit the templates and operator console commands.

## Read request timings

The console shows a recent per-instance ring, newest first. Receive covers the HTTP request, queue measures wait for a worker, handler measures application work and send covers the response lifetime. For streaming and WebSockets, send can include the time the connection stays open. Cancelled requests carry a result marker and may have no response status.

Trace entries hold a request ID, configured route pattern, method, status and durations. Use the request ID to match an entry to structured server logs. Route parameters, query strings, credentials and payloads are absent from traces. The job table exposes delivery state and attempts. Operators can retry a terminal failure after resolving its cause. A retry grants one more delivery using the same job ID and a new attempt number, up to 30 lifetime attempts. For a host application, set `.trace_capacity` and use `bare_server_traces` to copy a snapshot. [Diagnostic API](../include/bare_debug.h)

## Health and metrics

Use `/health/live` for the HTTP process and `/health/ready` for an SQLite check. Set `BARE_METRICS_KEY` to a separate 64-character key and send it as a bearer credential to `/metrics`. Restrict the metrics and operator routes to the intended deployment audience with the reverse proxy. SQLite job details are also available through `./build/app jobs`.

For delivery semantics and recovery, see [SQLite and jobs](storage.md#enqueue-in-the-commit).
