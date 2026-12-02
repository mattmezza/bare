# SQLite and background jobs

Open a pool with `bare_db_open`. A read or write transaction belongs to the caller until commit or rollback. Use bound values for SQL placeholders. File-backed handles for the same SQLite file share writer admission inside the process. SQLite coordinates with other processes.

```sh
./build/app migrate status
./build/app migrate plan
./build/app backup pre-change.db
./build/app migrate apply
./build/app checkpoint
```

An applied migration and its checksum enter the ledger in one transaction. Make changes in a new ordered migration. SQLite WAL needs local storage. Keep transactions brief and finish network or mail work outside the write lock.

The team starter uses four database connections for four request workers, and one for maintenance commands and the standalone worker. `BARE_DB_CACHE_KIB` sets the suggested SQLite page-cache size per connection. It defaults to 512 KiB. Set it to `0` to use SQLite's default. Use your query mix to measure the tradeoff. [Performance and memory](performance.md)

If a query or rendered result can be reused across requests, use the application cache and give it a key and an expiry. [Cache an expensive read](caching.md)

## Enqueue in the commit

Enqueue with `bare_job_enqueue` on your business transaction. A committed edit and its queued event therefore appear together. Jobs can be delivered more than once, including when a process dies after the delivery but before acknowledgement. Use the job ID as a durable idempotency key when your integration supports one. Keep the selected locale in the job.

```sh
install -d -m 700 mail
BARE_MAIL_DIR="$PWD/mail" ./build/app worker --once
./build/app jobs
```

The issue-change worker writes a localized `.eml` to the private inbox. The invitation worker uses the same renderer and can deliver over SMTP. [Email templates and previews](email.md)

Follow the deployment recovery procedure to restore a live snapshot. [Restore a pre-migration snapshot](deployment.md#restore-a-pre-migration-snapshot)

## Run a recurring job

Set `BARE_SCHEDULE_RETENTION=1` in the worker environment to queue retention at 03:00 UTC every day. Give `BARE_EXPORT_DIR` the same private volume used for exports. The worker polls every ten seconds and `./app schedule status` shows the interval, next UTC epoch, most recent queued slot, and number of skipped slots. With the operator console enabled, visit **Schedules** for the same information formatted in UTC.

Declare another `bare_schedule_spec` alongside the retention example and pass it to `bare_schedule_tick()`. Use a stable name, UTC epoch offset, interval, and normal job descriptor. The first call starts at the next matching slot, including the current second if it matches. Following downtime, a tick queues the newest due slot and counts the earlier skipped slots. The ledger update and job insertion commit together, so concurrent workers and repeated ticks cannot enqueue the same slot twice. Job delivery still uses the normal retry and lease rules. Use a new schedule name when changing the cadence and remove the old declaration from all workers.

[Schedule example](../starters/team/schedules.c) · [Queue and scheduler API](../include/bare_jobs.h)

## Deliver signed webhooks from the outbox

Call `bare_webhook_enqueue` inside the same transaction as the business change. Provide a topic, a JSON object of up to 3,900 bytes, and a retry limit. The durable job row is the outbox record. The team starter queues create, update, and delete events for public issues when webhook delivery is configured. Events contain the workspace and issue identifiers. They omit titles and other content. [Webhook API](../include/bare_webhook.h)

Build with `NETWORK=1` or use the network release. Configure `BARE_WEBHOOK_URL` and `BARE_WEBHOOK_SECRET` on both the server and worker. Use an operator-controlled HTTPS destination and a random 32–128 byte shared key. Set `BARE_WEBHOOK_CA` when the endpoint uses a private CA. Keep the destination configured while its queue drains. Use the operator console or `app jobs` to inspect failed deliveries.

The receiver gets `Bare-Delivery-Id`, `Bare-Topic`, `Bare-Timestamp`, and `Bare-Signature`. Verify the signature as `v1=` plus lowercase hex HMAC-SHA256 of `timestamp.id.topic.` followed by the exact request body. Compare signatures in constant time, allow a short clock skew, and record the stable delivery ID atomically with the receiver's side effect. Acknowledge a previously processed ID with a 2xx so the worker can finish. Failed sends retry with backoff and eventually become inspectable failed jobs. [HTTPS fixture](../tools/tls_smoke.py)

## Search workspace issues

The starter builds SQLite with FTS5 and indexes issue titles. The migration rebuilds the index from existing issues and installs triggers for inserts, title edits, and deletes. The shared issue service filters by workspace, role, and issue visibility before it applies the cursor and page limit.

Enter a phrase in **Search issue titles**, or call `GET /api/workspaces/acme/issues?q=release+notes&limit=10` with a workspace bearer token. Search treats punctuation and words as literal phrase input. Slug ordering and the `after` cursor work with or without a search. [Query implementation](../starters/team/issues.c) · [SQLite FTS5](https://www.sqlite.org/fts5.html)

## Set workspace quotas and feature rollouts

```sh
./build/app quotas set acme 2000 1000 536870912
./build/app quotas show acme
./build/app flags set issue-search 2500
./build/app flags override issue-search acme on
./build/app flags check issue-search acme
./build/app flags override issue-search acme inherit
```

The quota arguments cap issue count, file count, and total stored file bytes. Use `unlimited` for any argument. The service checks usage on the writer connection before inserting and returns HTTP 409 when a limit would be crossed. Lowering a quota preserves existing records and prevents further growth. A separate filesystem quota can bound temporary upload spools.

Rollouts use basis points. `2500` enables a flag for approximately a quarter of workspaces. A workspace and flag always hash to the same bucket, so increasing the threshold keeps already enrolled workspaces enabled. Explicit on or off overrides take precedence. The starter enables issue search by default and checks it after membership. Your services can call `app_flag_enabled` with a flag key and an explicit default. Keep access policy checks independent of flags. [Starter services](../starters/team/workspace_controls.c)

## Export workspace data and expire artifacts

```sh
install -d -m 700 exports
export BARE_EXPORT_DIR="$PWD/exports"
id=$(./build/app export request acme 1)
./build/app worker
# In a second shell with the same database and BARE_EXPORT_DIR:
./build/app export status "$id" 1
(umask 077; ./build/app export read "$id" 1 > "$HOME/acme.ndjson")
```

Set `id` to the export ID printed by `export request` if you read it from another shell. The starter allows the current workspace owner to request and read an export using the local operator CLI. The worker checks ownership again before it publishes. Each NDJSON line contains an issue or file metadata from one SQLite snapshot. The export includes private issues visible to the owner, with a combined cap of 50,000 records and 16 MiB. Store archives and downloaded copies outside version control. The export contains no file contents or account credentials.

An export expires seven days after the request. Queue `./build/app retention enqueue` from your deployment timer and keep the worker running with the same private export directory. The job removes expired archives, sessions, invitations, API tokens, and idempotency records in batches of 128, scheduling a continuation if any batch fills. Live issues, file contents, and job history are preserved. Files copied elsewhere and exported pre-change backups follow your storage policy. [CLI test](../tools/data_smoke.py)
