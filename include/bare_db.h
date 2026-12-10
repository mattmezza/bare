#ifndef BARE_DB_H
#define BARE_DB_H

#include "bare.h"

typedef struct bare_db bare_db;
typedef struct bare_tx bare_tx;
typedef struct bare_row bare_row;
struct sqlite3;

typedef struct {
    const char *path;
    unsigned connections; /* Defaults to four. In-memory databases use one. */
    unsigned busy_ms;     /* Defaults to 150 ms. */
    unsigned cache_kib;   /* Suggested page cache per connection. Zero uses SQLite's default. */
    /* Optional. Runs on the committing thread after each successful write
     * commit on this handle, including bare_db_write, bare_request_tx and
     * migrations, after write admission and pool locks are released. Keep it
     * short: wake a publisher, do not run SQL on this handle from it. */
    void (*committed)(void *context);
    void *commit_context;
    /* Keep temporary tables, indexes and large sorts in memory instead of
     * temporary files, for hosts without a writable temporary directory. */
    bool memory_temp;
} bare_db_options;

typedef enum { BARE_NULL, BARE_I64, BARE_TEXT, BARE_BLOB } bare_value_type;
typedef struct {
    bare_value_type type;
    int64_t i64;
    bare_str bytes;
} bare_value;

static inline bare_value bare_i64(int64_t value)
{
    return (bare_value){.type = BARE_I64, .i64 = value};
}

static inline bare_value bare_text(bare_str value)
{
    return (bare_value){.type = BARE_TEXT, .bytes = value};
}

/* A database owns a bounded pool. A transaction exclusively borrows a
 * connection on the calling thread. File-backed handles for the same SQLite
 * file share write admission. Close after all transactions finish. */
bare_status bare_db_open(const bare_db_options *, bare_db **);
bare_status bare_db_close(bare_db *);
/* Cumulative busy results for this handle. Pool includes write admission;
 * sqlite includes BUSY and LOCKED from begin, statements and commit. */
typedef struct { uint64_t pool, sqlite; } bare_db_contention;
bare_db_contention bare_db_contention_stats(const bare_db *);
bare_status bare_tx_begin_read(bare_db *, const bare_request *, bare_tx **);
bare_status bare_tx_begin_write(bare_db *, const bare_request *, bare_tx **);
/* Commit and rollback consume the handle, including when commit fails. */
bare_status bare_tx_commit(bare_tx *);
void bare_tx_rollback(bare_tx *);

/* SQL comes from the application. Values are bound in placeholder order.
 * A row is valid only within its callback, on the transaction's thread.
 * Callbacks must not recursively use the same transaction. */
typedef bare_status (*bare_row_callback)(const bare_row *, void *);
bare_status bare_tx_query(bare_tx *, const char *sql, const bare_value *, size_t,
                          bare_row_callback, void *);
bare_status bare_tx_exec(bare_tx *, const char *sql, const bare_value *, size_t, int64_t *changed);
bare_value bare_row_get(const bare_row *, unsigned column);

/* One-row reads use the first row and ignore the rest. A missing row returns
 * BARE_NOT_FOUND, and so does a NULL first column for i64 and text. i64 needs
 * an INTEGER column and text a TEXT column, otherwise BARE_INVALID. Text is
 * copied with a terminating NUL; when it does not fit, out is set to "" and
 * BARE_TOO_LARGE is returned. Row runs the callback for the first row only. */
bare_status bare_tx_i64(bare_tx *, const char *sql, const bare_value *, size_t, int64_t *out);
bare_status bare_tx_text(bare_tx *, const char *sql, const bare_value *, size_t,
                         char *out, size_t size);
bare_status bare_tx_row(bare_tx *, const char *sql, const bare_value *, size_t,
                        bare_row_callback, void *);
/* Rowid of the latest successful INSERT in this transaction, or zero. */
int64_t bare_tx_last_insert_id(const bare_tx *);
/* Rows changed by the latest completed bare_tx_exec, query or one-row
 * statement in this transaction. Read-only statements set it to zero. */
int64_t bare_tx_changes(const bare_tx *);
/* Heap JSON array with one object per row, keyed by column name. INTEGER and
 * REAL become numbers (non-finite REAL becomes null), TEXT strings and NULL
 * null. A BLOB column or invalid UTF-8 returns BARE_INVALID. Output past
 * 16 MiB returns BARE_TOO_LARGE, so bound the query with LIMIT. Release *out
 * with free(). Alias columns to keep keys unique. */
bare_status bare_tx_json(bare_tx *, const char *sql, const bare_value *, size_t,
                         char **out, size_t *length);
/* Escape hatch for SQLite APIs bare does not wrap, such as FTS5 auxiliary
 * functions. The handle stays valid on the transaction's thread until commit
 * or rollback. Finalize or reset your statements before then and do not change
 * handlers or the authorizer. Transaction control, savepoints, ATTACH and most
 * pragmas are denied. A read transaction rejects writes through the handle
 * with SQLITE_READONLY. Cancellation and busy limits still apply. */
struct sqlite3 *bare_tx_sqlite(bare_tx *);
typedef bare_status (*bare_transaction)(bare_tx *, void *);
bare_status bare_db_read(bare_db *, const bare_request *, bare_transaction, void *);
bare_status bare_db_write(bare_db *, const bare_request *, bare_transaction, void *);

/* One transaction shared by the guard, middleware and handler of a request.
 * The first call begins it; later calls return the same transaction. A read
 * call while a write is open gets the write. A write call while a read is
 * open ends the read and begins a write on the same connection, so the
 * snapshot moves forward: re-check state inside the write. On failure the
 * request has no transaction. Use one bare_db per request; another returns
 * BARE_INVALID. Call only from the request worker during dispatch and do not
 * commit or roll it back directly. When dispatch ends, before anything is
 * sent and before a stream, file or WebSocket starts, an open transaction
 * commits if the response status is below 400 and rolls back otherwise. A
 * failed commit replaces the response with the matching error, such as 503
 * for BARE_BUSY. The transaction holds a pooled connection for the rest of
 * the request, so size connections for concurrent workers plus background
 * users; an exhausted pool returns BARE_BUSY after busy_ms. */
bare_status bare_request_tx(bare_request *, bare_db *, bool write, bare_tx **out);
/* Ends the request transaction early, for example to observe the commit
 * status or before slow external I/O. Returns BARE_OK when none is open. A
 * later bare_request_tx begins a new transaction. */
bare_status bare_request_tx_finish(bare_request *, bool commit);

typedef bare_status (*bare_data_step)(bare_tx *);
typedef struct {
    const char *id;
    const char *sql;
    const char *step_version; /* Required and immutable when data_step is present. */
    bare_data_step data_step; /* No external I/O or transaction control. */
} bare_migration;

typedef enum { BARE_MIGRATE_STATUS, BARE_MIGRATE_PLAN, BARE_MIGRATE_APPLY } bare_migration_mode;
/* Observer runs on the caller thread. Its SHA-256 view lasts for the call.
 * Apply reports each successful commit in order. Plan reports pending entries. */
typedef void (*bare_migration_observer)(void *, const char *id, const char *sha256, bool applied);
bare_status bare_db_migrate(bare_db *, const bare_migration *, size_t, bare_migration_mode,
                            bare_migration_observer, void *);
/* Online snapshot to a new, exclusively created file. */
bare_status bare_db_backup(bare_db *, const char *destination);
typedef struct { int frames, checkpointed; uint64_t elapsed_ms; } bare_checkpoint;
/* A passive WAL checkpoint avoids waiting for readers. */
bare_status bare_db_checkpoint(bare_db *, bare_checkpoint *);
const char *bare_db_version(void);

#endif
