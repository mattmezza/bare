---
description: Apply and back up SQLite migrations, search workspace data, and manage quotas and exports.
---

<div id="sqlite-and-background-jobs" aria-hidden="true"></div>

# SQLite, migrations and backups

The team starter stores application data in SQLite. Use the app binary to review migrations, take a live backup, or inspect the deployed database.

## Migrate a database

```sh
./build/app migrate status
./build/app migrate plan
./build/app backup pre-change.db
./build/app migrate apply
./build/app checkpoint
```

An applied migration and its checksum enter the ledger in one transaction. Make changes in a new ordered migration. Follow the [recovery procedure](deployment.md#restore-a-pre-migration-snapshot) to restore a backup.

## Read and write from C

Open a pool with `bare_db_open()`. The read and write helpers run a transaction callback on the calling thread. Use bound values for SQL placeholders. File-backed handles for the same SQLite file share writer admission inside the process. SQLite coordinates with other processes. Use local storage for WAL, keep transactions brief, and finish network or mail work outside the write lock. [Database API](../include/bare_db.h)

The team starter uses four database connections for four request workers, and one for maintenance commands and the standalone worker. `BARE_DB_CACHE_KIB` sets the suggested SQLite page-cache size per connection. It defaults to 512 KiB. Set it to `0` to use SQLite's default. Use your query mix to measure the tradeoff. [Performance and memory](performance.md)

If a query or rendered result can be reused across requests, use the application cache and give it a key and an expiry. [Cache an expensive read](caching.md)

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

An export expires seven days after the request. Use the [recurring retention job](jobs.md#run-a-recurring-job) or queue `./build/app retention enqueue` from your deployment timer. Keep the worker running with the same private export directory. The job removes expired archives, sessions, invitations, API tokens, and idempotency records in batches of 128, scheduling a continuation if any batch fills. Live issues, file contents, and job history are preserved. Files copied elsewhere and exported pre-change backups follow your storage policy. [CLI test](../tools/data_smoke.py)

## Enqueue in the commit

Queue work in the same SQLite transaction as the business change. [Enqueue a job and run a worker](jobs.md#enqueue-in-the-commit)

## Run a recurring job

Use the worker's schedule ledger for fixed UTC intervals. [Set up nightly retention](jobs.md#run-a-recurring-job)

## Deliver signed webhooks from the outbox

Queue signed HTTPS deliveries alongside changes to public issues. [Configure the webhook outbox](jobs.md#deliver-signed-webhooks-from-the-outbox)
