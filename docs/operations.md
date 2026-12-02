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

Enable sampled trace export on the web process and worker to follow a request into its background job attempts. The request list shows the sampled trace ID. HTTP and job logs also show the span ID, so you can find the corresponding operation in the trace. [OpenTelemetry setup](trace-export.md)

## Health and metrics

Use `/health/live` for the HTTP process and `/health/ready` for an SQLite check. Set `BARE_METRICS_KEY` to a separate 64-character key and send it as a bearer credential to `/metrics`. Restrict the metrics and operator routes to the intended deployment audience with the reverse proxy. Use the HTTP stage histograms to tell whether a slow response waited for a worker or spent time in the handler. SQLite job details are also available through `./build/app jobs`. [Scrape metrics and correlate logs](observability.md)

For delivery semantics and recovery, see [SQLite and jobs](storage.md#enqueue-in-the-commit).

## Check a deployment before startup

Run `bare doctor` in a generated app after building it, or run `./app doctor` with the deployed binary's environment. The command checks the typed startup settings, configured volumes, and SQLite migration ledger. If you have enabled an identity provider, it prints the exact callback URLs to register. It reports driver selections and omits credentials. It exits unsuccessfully for invalid settings, missing paths or pending migrations.

Run `./app doctor --probe` to check SMTP authentication over TLS and a temporary S3 write, read and deletion. This sends no mail. The OIDC browser flow requires its own live check. Run the command as the service user so the filesystem checks reflect its access.

[Provider checks](deployment.md#verify-live-integrations) · [Typed settings](../starters/team/settings.h)

## Review the audit trail

The operator console's **Audit** page lists committed account, workspace and operator actions. Filter by exact workspace slug or action such as `member.removed`, `owner.transferred`, `token.revoked` or `quota.changed`. Local operators can also use `./app audit acme token.revoked` or `./app audit - identity.linked`.

Follow a rollout audit entry to see how that flag evaluates across workspaces, including expired overrides. [Rollout controls](rollouts.md)

Each entry contains a UTC timestamp, the actor type and local user ID when applicable, the workspace, a stable action, and a public target identifier. The starter records invitations, accepted memberships, account links, removals and transfers, API token actions, quota and rollout changes, operator grants and revocations, and job retries. It stores no raw tokens, identity claims, email addresses, or record bodies in the audit table. Older data starts with an empty audit trail on upgrade.

Call `bare_audit_record()` in the same write transaction as a business change. If the event insert fails, returning that status rolls the change back. `bare_audit_read()` is a bounded, cursor-based reader. Authorize the reader in your service. A person with unrestricted write access to the SQLite file can modify the audit data.

[Audit API](../include/bare_audit.h) · [Typed starter actions](../starters/team/audit.c)
