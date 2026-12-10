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

Set `bare_db_options.memory_temp` when the host has no writable temporary directory, such as a read-only container, so temporary tables and large sorts stay in memory. A single SQL value is limited to 4 MiB. Read larger legacy blobs incrementally with `sqlite3_blob_open` on the handle from `bare_tx_sqlite`.

## Share one transaction across a request

When the guard and the handler both need the database, ask for the request's transaction with `bare_request_tx()`. In this example, `app_db` is the handle the app opened at startup. The first call begins it, and every later call in the same request gets the same transaction and connection. Read helpers return one value, one row or a JSON array without a row callback.

```c
static bare_status guard(bare_request *request, bare_access access)
{
    (void)access;
    bare_tx *tx;
    int64_t user_id;
    bare_status status = bare_request_tx(request, app_db, false, &tx);
    if (status != BARE_OK) return status;
    const bare_value token = bare_text(bare_request_cookie(request, "session"));
    status = bare_tx_i64(tx, "SELECT user_id FROM sessions WHERE token = ?", &token, 1, &user_id);
    return status == BARE_NOT_FOUND ? BARE_UNAUTHENTICATED : status;
}

static bare_response *add_note(bare_request *request)
{
    bare_tx *tx;
    const bare_value title = bare_text(BARE_STR("Call the venue"));
    bare_status status = bare_request_tx(request, app_db, true, &tx);
    if (status == BARE_OK)
        status = bare_tx_exec(tx, "INSERT INTO notes(title) VALUES (?)", &title, 1, NULL);
    if (status != BARE_OK) return bare_error(request, status);

    char *json;
    size_t length;
    const bare_value id = bare_i64(bare_tx_last_insert_id(tx));
    status = bare_tx_json(tx, "SELECT id, title FROM notes WHERE id = ?", &id, 1, &json, &length);
    if (status != BARE_OK) return bare_error(request, status);
    bare_response *response = bare_reply(request, 201, "application/json", (bare_str){json, length});
    free(json);
    return response;
}
```

When dispatch ends, bare commits the transaction if the response status is below 400 and rolls it back otherwise. Both happen before anything is sent, including before a stream, file or WebSocket starts. If the commit fails, the client gets the matching error instead, such as 503 when the database stays busy. Call `bare_request_tx_finish(request, true)` to commit early and see the result, or before slow external I/O. A later call begins a new transaction.

The guard's read becomes a write when the handler asks for one. bare ends the read and begins a write on the same connection, so check the state your write depends on again inside the write. Don't commit or roll back the request transaction yourself, and use one database handle per request.

The other helpers:

- `bare_tx_text()` copies one TEXT value into your buffer and returns `BARE_TOO_LARGE` if it doesn't fit. `bare_tx_row()` runs your callback for the first row only.
- One-value and one-row helpers return `BARE_NOT_FOUND` when there is no row. `bare_tx_i64()` and `bare_tx_text()` also return it for a NULL value, and return `BARE_INVALID` for a value of another type.
- `bare_tx_json()` writes integers and REAL values as numbers, TEXT as strings and NULL as null. A BLOB column returns `BARE_INVALID`. Release the result with `free()`.
- `bare_tx_changes()` reports the rows changed by the latest statement in the transaction.
- `bare_tx_sqlite()` returns the transaction's SQLite handle for APIs bare doesn't wrap, such as FTS5 auxiliary functions. Finalize your statements before the transaction ends. bare denies transaction control through the handle, and a read transaction rejects writes made through it.

A request transaction keeps its pooled connection until the request finishes. Set `bare_db_options.connections` to cover the request workers plus jobs and other background users of the same handle. When every connection is taken, `bare_request_tx()` waits up to `busy_ms` and then returns `BARE_BUSY`.

To react to committed writes, set `bare_db_options.committed`. bare calls it on the committing thread after each successful write commit, outside the write lock. Use it to wake a publisher, and don't run SQL on the same handle from it.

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
