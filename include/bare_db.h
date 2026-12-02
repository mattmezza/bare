#ifndef BARE_DB_H
#define BARE_DB_H

#include "bare.h"

typedef struct bare_db bare_db;
typedef struct bare_tx bare_tx;
typedef struct bare_row bare_row;

typedef struct {
    const char *path;
    unsigned connections; /* Defaults to four. In-memory databases use one. */
    unsigned busy_ms;     /* Defaults to 150 ms. */
    unsigned cache_kib;   /* Suggested page cache per connection. Zero uses SQLite's default. */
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
typedef bare_status (*bare_transaction)(bare_tx *, void *);
bare_status bare_db_read(bare_db *, const bare_request *, bare_transaction, void *);
bare_status bare_db_write(bare_db *, const bare_request *, bare_transaction, void *);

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
