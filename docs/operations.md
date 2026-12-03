# Diagnostics and audit

Start with the request ID when a request fails. Match the `X-Request-Id` response header to the structured log or the per-instance request snapshot. Use the stage timings to see where the request spent its time.

## Read request timings

For an embedded or custom server, set `.trace_capacity` in `bare_server_options`. Copy a snapshot into caller-owned storage when you need it.

```c
bare_trace recent[16];
size_t count = bare_server_traces(server, recent, 16);
```

The snapshot is newest first. Receive covers the HTTP request, queue measures wait for a worker, handler measures application work and send covers the response lifetime. For streaming and WebSockets, send can include the time the connection stays open. Cancelled requests carry a result marker and may have no response status.

Trace entries hold a request ID, configured route pattern, method, status and durations. Use the request ID to match an entry to structured server logs. Route parameters, query strings, credentials and payloads are absent from traces. The job table exposes delivery state and attempts. Operators can retry a terminal failure after resolving its cause. A retry grants one more delivery using the same job ID and a new attempt number, up to 30 lifetime attempts. [Operator console walkthrough](team-operations.md#open-the-operator-console) · [Diagnostic API](../include/bare_debug.h)

Enable sampled trace export on the web process and worker to follow a request into its background job attempts. The request list shows the sampled trace ID. HTTP and job logs also show the span ID, so you can find the corresponding operation in the trace. [OpenTelemetry setup](trace-export.md)

## Health and metrics

Use `/health/live` for the HTTP process and `/health/ready` for an SQLite check. Set `BARE_METRICS_KEY` to a separate 64-character key and send it as a bearer credential to `/metrics`. Restrict the metrics and operator routes to the intended deployment audience with the reverse proxy. Use the HTTP stage histograms to tell whether a slow response waited for a worker or spent time in the handler. SQLite job details are also available through `./build/app jobs`. [Scrape metrics and correlate logs](observability.md)

For delivery semantics and recovery, see [Jobs and scheduling](jobs.md#handle-retries).

## Check a deployment before startup

Run `bare doctor` in a generated app after building it, or run `./app doctor` with the deployed binary's environment. The command checks the typed startup settings, configured volumes, and SQLite migration ledger. If you have enabled an identity provider, it prints the exact callback URLs to register. It reports driver selections and omits credentials. It exits unsuccessfully for invalid settings, missing paths or pending migrations.

Run `./app doctor --probe` to check SMTP authentication over TLS and a temporary S3 write, read and deletion. This sends no mail. The OIDC browser flow requires its own live check. Run the command as the service user so the filesystem checks reflect its access.

[Provider checks](deployment.md#verify-live-integrations) · [Typed settings](../starters/team/settings.h)

## Review the audit trail

Call `bare_audit_record()` in the write transaction that makes a change. For example, record a revoked credential using a stable event name and the credential's public ID.

```c
return bare_audit_record(tx, &(bare_audit_event){
    .at = now,
    .actor = BARE_AUDIT_USER,
    .actor_id = user_id,
    .workspace = workspace_slug,
    .action = BARE_STR("token.revoked"),
    .target = credential_id,
});
```

Propagate a failed audit insert so the change also rolls back. Use `bare_audit_read()` for a bounded, cursor-based read. Authorize the reader and keep payloads, raw tokens and private contact data out of audit fields. Protect SQLite write access because anyone with it can modify the audit data.

[Audit API](../include/bare_audit.h) · [Try the audit view](team-operations.md#open-the-operator-console)
