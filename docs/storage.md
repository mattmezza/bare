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

## Enqueue in the commit

Enqueue with `bare_job_enqueue` on your business transaction. A committed edit and its queued event therefore appear together. Jobs can be delivered more than once, including when a process dies after the delivery but before acknowledgement. Use the job ID as a durable idempotency key when your integration supports one. Keep the selected locale in the job.

```sh
install -d -m 700 mail
BARE_MAIL_DIR="$PWD/mail" ./build/app worker --once
./build/app jobs
```

See [deployment recovery](deployment.md#restore-a-pre-migration-snapshot) to restore a live snapshot.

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
