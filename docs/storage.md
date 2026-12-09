---
description: Apply and back up SQLite migrations, search workspace data, and manage quotas and exports.
---

<div id="sqlite-and-background-jobs" aria-hidden="true"></div>

# SQLite, migrations and backups

Use SQLite from an ordinary C handler, with a bound query or a short transaction. Use the app executable for migrations and online backups.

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

Open a pool once with `bare_db_open()`. To update a task, pass a short callback to `bare_db_write()`. Here the workspace is taken from trusted application context.

```c
typedef struct {
    int64_t workspace_id, task_id;
} task_key;

static bare_status complete_task(bare_tx *tx, void *context)
{
    const task_key *task = context;
    const bare_value args[] = {bare_i64(task->workspace_id), bare_i64(task->task_id)};
    int64_t changed;
    bare_status status = bare_tx_exec(tx,
        "UPDATE tasks SET done = 1 WHERE workspace_id = ? AND id = ?",
        args, 2, &changed);
    if (status != BARE_OK) return status;
    return changed == 1 ? BARE_OK : BARE_NOT_FOUND;
}
```

Call `bare_db_write(db, request, complete_task, &task)` after applying your service's resource policy. The helper commits on success and rolls back on error. Use `bare_db_read()` with `bare_tx_query()` for reads. Copy any data you keep after the row callback. Pass the request to let SQLite work honor its deadline. File-backed handles for the same SQLite file share writer admission inside the process. SQLite coordinates with other processes. Use local storage for WAL, keep transactions brief, and finish network or mail work outside the write lock. [Database API](../include/bare_db.h)

Use a small connection pool sized for the workers that access it. Adjust `bare_db_options.cache_kib` to tune the suggested page-cache size per connection. Use your query mix to measure the tradeoff. [Performance and memory](performance.md)

If a query or rendered result can be reused across requests, use the application cache and give it a key and an expiry. [Cache an expensive read](caching.md)

<div id="search-workspace-issues" aria-hidden="true"></div>
<div id="set-workspace-quotas-and-feature-rollouts" aria-hidden="true"></div>
<div id="export-workspace-data-and-expire-artifacts" aria-hidden="true"></div>

## Search and manage workspace data

SQLite builds with FTS5. Bind search input as a value and apply visibility and tenant predicates before pagination. Check quotas in the same write transaction that consumes them. Generate exports on a worker so a slow export leaves request workers free.

[Worked example for search, quotas and exports](team-operations.md#search-workspace-issues)

## Enqueue in the commit

Queue work in the same SQLite transaction as the business change. [Enqueue a job and run a worker](jobs.md#enqueue-in-the-commit)

## Run a recurring job

Use the worker's schedule ledger for fixed UTC intervals. [Declare a schedule](jobs.md#run-a-recurring-job)

## Deliver signed webhooks from the outbox

Queue signed HTTPS deliveries to per-subscription or operator endpoints alongside a business change. [Configure the webhook outbox](jobs.md#deliver-signed-webhooks-from-the-outbox)
