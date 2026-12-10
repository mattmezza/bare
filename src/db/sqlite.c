#include "bare_db.h"
#include "internal.h"

#include <fcntl.h>
#include <errno.h>
#include <limits.h>
#include <openssl/evp.h>
#include <pthread.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <yyjson.h>

#define STATEMENT_CACHE 16
#define JSON_LIMIT (16 * 1024 * 1024)

typedef struct {
    char *sql;
    sqlite3_stmt *statement;
} cached_statement;

typedef struct {
    sqlite3 *sql;
    cached_statement cache[STATEMENT_CACHE];
    unsigned next_statement;
    bool checked_out, transaction_control, migration_sql, query_only;
} connection;

typedef struct writer_gate {
    struct writer_gate *next;
    dev_t device;
    ino_t inode;
    size_t references;
    atomic_bool busy;
} writer_gate;

/* SQLite owns the file descriptors and cross-process locks. The registry only
 * coordinates transactions across handles that already refer to one file. */
static pthread_mutex_t registry_mutex = PTHREAD_MUTEX_INITIALIZER;
static writer_gate *registry;

static writer_gate *retain_gate(const struct stat *identity)
{
    pthread_mutex_lock(&registry_mutex);
    writer_gate *gate = registry;
    while (gate && (gate->device != identity->st_dev || gate->inode != identity->st_ino))
        gate = gate->next;
    if (!gate) {
        gate = calloc(1, sizeof(*gate));
        if (gate) {
            gate->device = identity->st_dev;
            gate->inode = identity->st_ino;
            atomic_init(&gate->busy, false);
            gate->next = registry;
            registry = gate;
        }
    }
    if (gate) ++gate->references;
    pthread_mutex_unlock(&registry_mutex);
    return gate;
}

static void release_gate(writer_gate *gate)
{
    if (!gate) return;
    pthread_mutex_lock(&registry_mutex);
    if (!--gate->references) {
        writer_gate **link = &registry;
        while (*link != gate) link = &(*link)->next;
        *link = gate->next;
        free(gate);
    }
    pthread_mutex_unlock(&registry_mutex);
}

struct bare_db {
    pthread_mutex_t mutex;
    connection *connections;
    unsigned count, busy_ms;
    bool writer;
    writer_gate *gate;
    atomic_uint_fast64_t busy_pool, busy_sqlite;
    void (*committed)(void *);
    void *commit_context;
};

struct bare_tx {
    bare_db *db;
    connection *connection;
    const bare_request *request;
    bare_request *owner; /* Set for the transaction from bare_request_tx. */
    uint64_t busy_until;
    int64_t changes;
    bool write, running;
};

struct bare_row { sqlite3_stmt *statement; };

static bare_status result(int status)
{
    switch (status & 255) {
    case SQLITE_OK: case SQLITE_DONE: case SQLITE_ROW: return BARE_OK;
    case SQLITE_BUSY: case SQLITE_LOCKED: return BARE_BUSY;
    case SQLITE_CONSTRAINT: return BARE_CONFLICT;
    case SQLITE_INTERRUPT: return BARE_CANCELLED;
    case SQLITE_TOOBIG: return BARE_TOO_LARGE;
    case SQLITE_CANTOPEN: case SQLITE_IOERR: case SQLITE_READONLY: return BARE_IO;
    default: return BARE_INTERNAL;
    }
}

static void pause_one_ms(void)
{
    struct timespec interval = {.tv_nsec = 1000000};
    nanosleep(&interval, NULL);
}

static bool cancelled(const bare_tx *transaction)
{
    return transaction->request && bare_request_cancelled(transaction->request);
}

static int progress(void *argument)
{
    return cancelled(argument);
}

static int busy(void *argument, int attempts)
{
    (void)attempts;
    bare_tx *transaction = argument;
    if (cancelled(transaction) || bare_now_ms() >= transaction->busy_until) return 0;
    pause_one_ms();
    return 1;
}

static int authorizer(void *argument, int operation, const char *first, const char *second,
                      const char *db, const char *trigger)
{
    connection *conn = argument;
    if (conn->migration_sql &&
        ((first && !sqlite3_stricmp(first, "bare_migrations")) ||
         (second && !sqlite3_stricmp(second, "bare_migrations")))) return SQLITE_DENY;
    (void)db;
    (void)trigger;
    switch (operation) {
    case SQLITE_TRANSACTION: return conn->transaction_control ? SQLITE_OK : SQLITE_DENY;
    case SQLITE_PRAGMA:
        /* bare toggles query_only around raw handles on read transactions. */
        if (conn->transaction_control && first && !sqlite3_stricmp(first, "query_only"))
            return SQLITE_OK;
        /* SQLite's FTS5 backend consults the read-only database version. */
        if (first && !second && !sqlite3_stricmp(first, "data_version")) return SQLITE_OK;
        return conn->migration_sql && first && !sqlite3_stricmp(first, "quick_check")
            ? SQLITE_OK : SQLITE_DENY;
    case SQLITE_SAVEPOINT: case SQLITE_ATTACH: case SQLITE_DETACH:
        return SQLITE_DENY;
    default:
        return SQLITE_OK;
    }
}

static int transaction_control(bare_tx *transaction, const char *sql)
{
    connection *conn = transaction->connection;
    conn->transaction_control = true;
    int rc = sqlite3_exec(conn->sql, sql, NULL, NULL, NULL);
    conn->transaction_control = false;
    return rc;
}

static void disconnect(connection *conn)
{
    for (size_t i = 0; i < STATEMENT_CACHE; ++i) {
        sqlite3_finalize(conn->cache[i].statement);
        free(conn->cache[i].sql);
    }
    if (conn->sql) sqlite3_close(conn->sql);
}

bare_status bare_db_open(const bare_db_options *options, bare_db **out)
{
    if (!out) return BARE_INVALID;
    *out = NULL;
    if (!options || !options->path || !*options->path || options->connections > 128 ||
        options->busy_ms > 60000 || options->cache_kib > 65536) return BARE_INVALID;
    bare_db *db = calloc(1, sizeof(*db));
    if (!db) return BARE_INTERNAL;
    atomic_init(&db->busy_pool, 0);
    atomic_init(&db->busy_sqlite, 0);
    db->count = options->connections ? options->connections : 4;
    bool memory = !strcmp(options->path, ":memory:");
    if (memory) db->count = 1;
    db->busy_ms = options->busy_ms ? options->busy_ms : 150;
    db->committed = options->committed;
    db->commit_context = options->commit_context;
    db->connections = calloc(db->count, sizeof(*db->connections));
    if (!db->connections || pthread_mutex_init(&db->mutex, NULL)) {
        free(db->connections);
        free(db);
        return BARE_INTERNAL;
    }
    char page_cache[40];
    if (options->cache_kib)
        snprintf(page_cache, sizeof(page_cache), "PRAGMA cache_size=-%u", options->cache_kib);
    for (unsigned i = 0; i < db->count; ++i) {
        connection *conn = &db->connections[i];
        int rc = sqlite3_open_v2(options->path, &conn->sql,
                                 SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX, NULL);
        if (rc == SQLITE_OK) rc = sqlite3_busy_timeout(conn->sql, (int)db->busy_ms);
        if (rc == SQLITE_OK) rc = sqlite3_exec(conn->sql,
            "PRAGMA foreign_keys=ON; PRAGMA trusted_schema=OFF; PRAGMA journal_mode=WAL;"
            "PRAGMA synchronous=FULL; PRAGMA wal_autocheckpoint=1000;",
            NULL, NULL, NULL);
        if (rc == SQLITE_OK && options->cache_kib)
            rc = sqlite3_exec(conn->sql, page_cache, NULL, NULL, NULL);
        if (rc == SQLITE_OK && options->memory_temp)
            rc = sqlite3_exec(conn->sql, "PRAGMA temp_store=MEMORY", NULL, NULL, NULL);
        if (rc != SQLITE_OK) {
            bare_db_close(db);
            return result(rc);
        }
        sqlite3_limit(conn->sql, SQLITE_LIMIT_LENGTH, 4 * 1024 * 1024);
        sqlite3_limit(conn->sql, SQLITE_LIMIT_SQL_LENGTH, 1024 * 1024);
        sqlite3_limit(conn->sql, SQLITE_LIMIT_ATTACHED, 0);
        sqlite3_db_config(conn->sql, SQLITE_DBCONFIG_DEFENSIVE, 1, NULL);
        sqlite3_set_authorizer(conn->sql, authorizer, conn);
    }
    if (!memory) {
        struct stat identity;
        const char *filename = sqlite3_db_filename(db->connections[0].sql, "main");
        if (!filename || stat(filename, &identity) || !S_ISREG(identity.st_mode)) {
            bare_db_close(db);
            return BARE_IO;
        }
        db->gate = retain_gate(&identity);
        if (!db->gate) {
            bare_db_close(db);
            return BARE_INTERNAL;
        }
    }
    *out = db;
    return BARE_OK;
}

bare_db_contention bare_db_contention_stats(const bare_db *db)
{
    if (!db) return (bare_db_contention){0};
    return (bare_db_contention){.pool = atomic_load_explicit(&db->busy_pool, memory_order_relaxed),
        .sqlite = atomic_load_explicit(&db->busy_sqlite, memory_order_relaxed)};
}

static bare_status record_busy(bare_db *db, bare_status status)
{
    if (status == BARE_BUSY) atomic_fetch_add_explicit(&db->busy_sqlite, 1, memory_order_relaxed);
    return status;
}

bare_status bare_db_close(bare_db *db)
{
    if (!db) return BARE_INVALID;
    pthread_mutex_lock(&db->mutex);
    for (unsigned i = 0; i < db->count; ++i) {
        if (db->connections[i].checked_out) {
            pthread_mutex_unlock(&db->mutex);
            return BARE_BUSY;
        }
    }
    for (unsigned i = 0; i < db->count; ++i) disconnect(&db->connections[i]);
    pthread_mutex_unlock(&db->mutex);
    pthread_mutex_destroy(&db->mutex);
    release_gate(db->gate);
    free(db->connections);
    free(db);
    return BARE_OK;
}

static void clear_query_only(bare_tx *transaction)
{
    connection *conn = transaction->connection;
    if (conn->query_only) transaction_control(transaction, "PRAGMA query_only=0");
    conn->query_only = false;
}

static void release(bare_tx *transaction)
{
    bare_db *db = transaction->db;
    sqlite3 *sql = transaction->connection->sql;
    clear_query_only(transaction);
    sqlite3_progress_handler(sql, 0, NULL, NULL);
    sqlite3_busy_handler(sql, NULL, NULL);
    pthread_mutex_lock(&db->mutex);
    transaction->connection->checked_out = false;
    if (transaction->write) {
        if (db->gate) atomic_store(&db->gate->busy, false);
        db->writer = false;
    }
    pthread_mutex_unlock(&db->mutex);
    free(transaction);
}

/* Waits for a free connection and, for a write, write admission. With held
 * set, the caller already owns that connection and waits only for admission. */
static bare_status claim(bare_db *db, const bare_request *request, bool write, uint64_t until,
                         connection *held, connection **out)
{
    connection *conn = NULL;
    while (!conn) {
        if (request && bare_request_cancelled(request)) return BARE_CANCELLED;
        pthread_mutex_lock(&db->mutex);
        if (!write || !db->writer) {
            for (unsigned i = 0; i < db->count; ++i) {
                connection *candidate = held ? held : &db->connections[i];
                if (held || !candidate->checked_out) {
                    if (write && db->gate && atomic_exchange(&db->gate->busy, true)) break;
                    conn = candidate;
                    conn->checked_out = true;
                    if (write) db->writer = true;
                    break;
                }
            }
        }
        pthread_mutex_unlock(&db->mutex);
        if (!conn) {
            if (bare_now_ms() >= until) {
                atomic_fetch_add_explicit(&db->busy_pool, 1, memory_order_relaxed);
                return BARE_BUSY;
            }
            pause_one_ms();
        }
    }
    *out = conn;
    return BARE_OK;
}

static bare_status acquire(bare_db *db, const bare_request *request, bool write, bare_tx **out)
{
    if (!db || !out) return BARE_INVALID;
    *out = NULL;
    bare_tx *transaction = malloc(sizeof(*transaction));
    if (!transaction) return BARE_INTERNAL;
    uint64_t until = bare_now_ms() + db->busy_ms;
    connection *conn;
    bare_status status = claim(db, request, write, until, NULL, &conn);
    if (status != BARE_OK) {
        free(transaction);
        return status;
    }
    *transaction = (bare_tx){.db = db, .connection = conn, .request = request,
                             .busy_until = until, .write = write};
    sqlite3_busy_handler(conn->sql, busy, transaction);
    sqlite3_progress_handler(conn->sql, 2000, progress, transaction);
    *out = transaction;
    return BARE_OK;
}

static bare_status begin(bare_db *db, const bare_request *request, bool write, bare_tx **out)
{
    bare_status status = acquire(db, request, write, out);
    if (status != BARE_OK) return status;
    bare_tx *transaction = *out;
    int rc = transaction_control(transaction, write ? "BEGIN IMMEDIATE" : "BEGIN");
    if (rc == SQLITE_OK) {
        sqlite3_set_last_insert_rowid(transaction->connection->sql, 0);
        return BARE_OK;
    }
    status = cancelled(transaction) ? BARE_CANCELLED : record_busy(db, result(rc));
    release(transaction);
    *out = NULL;
    return status;
}

bare_status bare_tx_begin_read(bare_db *db, const bare_request *request, bare_tx **out)
{
    return begin(db, request, false, out);
}

bare_status bare_tx_begin_write(bare_db *db, const bare_request *request, bare_tx **out)
{
    return begin(db, request, true, out);
}

void bare_tx_rollback(bare_tx *transaction)
{
    if (!transaction) return;
    if (transaction->owner) transaction->owner->tx = NULL;
    sqlite3_progress_handler(transaction->connection->sql, 0, NULL, NULL);
    transaction_control(transaction, "ROLLBACK");
    release(transaction);
}

bare_status bare_tx_commit(bare_tx *transaction)
{
    if (!transaction) return BARE_INVALID;
    if (cancelled(transaction)) {
        bare_tx_rollback(transaction);
        return BARE_CANCELLED;
    }
    if (transaction->owner) transaction->owner->tx = NULL;
    bare_db *db = transaction->db;
    bool write = transaction->write;
    transaction->busy_until = bare_now_ms() + db->busy_ms;
    bare_status status = record_busy(db, result(transaction_control(transaction, "COMMIT")));
    if (status != BARE_OK) {
        bare_tx_rollback(transaction);
        return status;
    }
    release(transaction);
    if (write && db->committed) db->committed(db->commit_context);
    return BARE_OK;
}

static bare_status prepare(connection *conn, const char *sql, sqlite3_stmt **out)
{
    for (unsigned i = 0; i < STATEMENT_CACHE; ++i) {
        if (conn->cache[i].sql && !strcmp(conn->cache[i].sql, sql)) {
            *out = conn->cache[i].statement;
            return BARE_OK;
        }
    }
    const char *tail = NULL;
    sqlite3_stmt *statement = NULL;
    int rc = sqlite3_prepare_v3(conn->sql, sql, -1, SQLITE_PREPARE_PERSISTENT, &statement, &tail);
    if (rc != SQLITE_OK) return result(rc);
    if (!statement || *tail) {
        sqlite3_finalize(statement);
        return BARE_INVALID;
    }
    char *copy = strdup(sql);
    if (!copy) {
        sqlite3_finalize(statement);
        return BARE_INTERNAL;
    }
    cached_statement *slot = &conn->cache[conn->next_statement++ % STATEMENT_CACHE];
    sqlite3_finalize(slot->statement);
    free(slot->sql);
    *slot = (cached_statement){copy, statement};
    *out = statement;
    return BARE_OK;
}

static int bind_value(sqlite3_stmt *statement, int index, bare_value value)
{
    switch (value.type) {
    case BARE_NULL: return sqlite3_bind_null(statement, index);
    case BARE_I64: return sqlite3_bind_int64(statement, index, value.i64);
    case BARE_TEXT:
        if (value.bytes.len && !value.bytes.data) return SQLITE_MISUSE;
        return sqlite3_bind_text64(statement, index, value.bytes.data ? value.bytes.data : "",
                                   value.bytes.len, SQLITE_TRANSIENT, SQLITE_UTF8);
    case BARE_BLOB:
        if (value.bytes.len && !value.bytes.data) return SQLITE_MISUSE;
        return sqlite3_bind_blob64(statement, index, value.bytes.data ? value.bytes.data : "",
                                   value.bytes.len, SQLITE_TRANSIENT);
    }
    return SQLITE_MISUSE;
}

static bare_status run(bare_tx *transaction, const char *sql, const bare_value *values,
                       size_t count, bare_row_callback callback, void *context, int64_t *changed,
                       bool first_only)
{
    if (!transaction || !sql || (count && !values) || transaction->running) return BARE_INVALID;
    if (cancelled(transaction)) return BARE_CANCELLED;
    sqlite3_stmt *statement = NULL;
    bare_status status = prepare(transaction->connection, sql, &statement);
    if (status != BARE_OK) return record_busy(transaction->db, status);
    if (count != (size_t)sqlite3_bind_parameter_count(statement) ||
        (!transaction->write && !sqlite3_stmt_readonly(statement)) ||
        (!callback && sqlite3_column_count(statement))) return BARE_INVALID;

    transaction->busy_until = bare_now_ms() + transaction->db->busy_ms;
    transaction->running = true;
    int rc = SQLITE_OK;
    for (size_t i = 0; i < count && rc == SQLITE_OK; ++i) {
        rc = bind_value(statement, (int)i + 1, values[i]);
    }
    if (rc == SQLITE_OK) {
        while ((rc = sqlite3_step(statement)) == SQLITE_ROW) {
            bare_row row = {.statement = statement};
            status = callback(&row, context);
            if (status != BARE_OK || first_only) break;
        }
    }
    if (sqlite3_stmt_readonly(statement)) transaction->changes = 0;
    else if (rc == SQLITE_DONE) transaction->changes = sqlite3_changes64(transaction->connection->sql);
    if (changed && rc == SQLITE_DONE) *changed = transaction->changes;
    sqlite3_reset(statement);
    sqlite3_clear_bindings(statement);
    transaction->running = false;
    if (cancelled(transaction)) return BARE_CANCELLED;
    return status == BARE_OK ? record_busy(transaction->db, result(rc)) : status;
}

bare_status bare_tx_query(bare_tx *transaction, const char *sql, const bare_value *values,
                          size_t count, bare_row_callback callback, void *context)
{
    if (!callback) return BARE_INVALID;
    return run(transaction, sql, values, count, callback, context, NULL, false);
}

bare_status bare_tx_exec(bare_tx *transaction, const char *sql, const bare_value *values,
                         size_t count, int64_t *changed)
{
    return run(transaction, sql, values, count, NULL, NULL, changed, false);
}

bare_value bare_row_get(const bare_row *row, unsigned column)
{
    if (column >= (unsigned)sqlite3_column_count(row->statement)) return (bare_value){0};
    int index = (int)column;
    switch (sqlite3_column_type(row->statement, index)) {
    case SQLITE_INTEGER: return bare_i64(sqlite3_column_int64(row->statement, index));
    case SQLITE_TEXT: {
        const char *data = (const char *)sqlite3_column_text(row->statement, index);
        return bare_text((bare_str){data, (size_t)sqlite3_column_bytes(row->statement, index)});
    }
    case SQLITE_BLOB: {
        const char *data = sqlite3_column_blob(row->statement, index);
        return (bare_value){.type = BARE_BLOB,
                            .bytes = {data, (size_t)sqlite3_column_bytes(row->statement, index)}};
    }
    default: return (bare_value){0};
    }
}

typedef struct {
    bare_row_callback callback;
    void *context;
    bool found;
} first_row;

static bare_status visit_first(const bare_row *row, void *argument)
{
    first_row *first = argument;
    first->found = true;
    return first->callback(row, first->context);
}

bare_status bare_tx_row(bare_tx *transaction, const char *sql, const bare_value *values,
                        size_t count, bare_row_callback callback, void *context)
{
    if (!callback) return BARE_INVALID;
    first_row first = {callback, context, false};
    bare_status status = run(transaction, sql, values, count, visit_first, &first, NULL, true);
    return status == BARE_OK && !first.found ? BARE_NOT_FOUND : status;
}

static bare_status read_i64(const bare_row *row, void *argument)
{
    switch (sqlite3_column_type(row->statement, 0)) {
    case SQLITE_INTEGER: *(int64_t *)argument = sqlite3_column_int64(row->statement, 0); return BARE_OK;
    case SQLITE_NULL: return BARE_NOT_FOUND;
    default: return BARE_INVALID;
    }
}

bare_status bare_tx_i64(bare_tx *transaction, const char *sql, const bare_value *values,
                        size_t count, int64_t *out)
{
    if (!out) return BARE_INVALID;
    *out = 0;
    return bare_tx_row(transaction, sql, values, count, read_i64, out);
}

typedef struct {
    char *data;
    size_t size;
} text_buffer;

static bare_status read_text(const bare_row *row, void *argument)
{
    text_buffer *buffer = argument;
    switch (sqlite3_column_type(row->statement, 0)) {
    case SQLITE_TEXT: break;
    case SQLITE_NULL: return BARE_NOT_FOUND;
    default: return BARE_INVALID;
    }
    const unsigned char *text = sqlite3_column_text(row->statement, 0);
    size_t length = (size_t)sqlite3_column_bytes(row->statement, 0);
    if (!text) return BARE_INTERNAL;
    if (length >= buffer->size) return BARE_TOO_LARGE;
    memcpy(buffer->data, text, length);
    buffer->data[length] = '\0';
    return BARE_OK;
}

bare_status bare_tx_text(bare_tx *transaction, const char *sql, const bare_value *values,
                         size_t count, char *out, size_t size)
{
    if (!out || !size) return BARE_INVALID;
    *out = '\0';
    text_buffer buffer = {out, size};
    return bare_tx_row(transaction, sql, values, count, read_text, &buffer);
}

int64_t bare_tx_last_insert_id(const bare_tx *transaction)
{
    return transaction ? sqlite3_last_insert_rowid(transaction->connection->sql) : 0;
}

int64_t bare_tx_changes(const bare_tx *transaction)
{
    return transaction ? transaction->changes : 0;
}

typedef struct {
    yyjson_mut_doc *doc;
    yyjson_mut_val *rows;
    size_t bytes;
} json_rows;

static bare_status json_row(const bare_row *row, void *argument)
{
    json_rows *json = argument;
    sqlite3_stmt *statement = row->statement;
    yyjson_mut_doc *doc = json->doc;
    yyjson_mut_val *object = yyjson_mut_obj(doc);
    if (!object || !yyjson_mut_arr_append(json->rows, object)) return BARE_INTERNAL;
    int columns = sqlite3_column_count(statement);
    for (int i = 0; i < columns; ++i) {
        const char *name = sqlite3_column_name(statement, i);
        yyjson_mut_val *value = NULL;
        size_t bytes = 0;
        switch (sqlite3_column_type(statement, i)) {
        case SQLITE_INTEGER: value = yyjson_mut_sint(doc, sqlite3_column_int64(statement, i)); break;
        case SQLITE_FLOAT: value = yyjson_mut_real(doc, sqlite3_column_double(statement, i)); break;
        case SQLITE_NULL: value = yyjson_mut_null(doc); break;
        case SQLITE_TEXT:
            bytes = (size_t)sqlite3_column_bytes(statement, i);
            value = yyjson_mut_strncpy(doc, (const char *)sqlite3_column_text(statement, i), bytes);
            break;
        default: return BARE_INVALID;
        }
        if (!name) return BARE_INTERNAL;
        /* Escaping can grow text up to six times; count it conservatively. */
        json->bytes += strlen(name) + bytes * 6 + 32;
        if (json->bytes > JSON_LIMIT) return BARE_TOO_LARGE;
        if (!value || !yyjson_mut_obj_add(object, yyjson_mut_strcpy(doc, name), value))
            return BARE_INTERNAL;
    }
    return BARE_OK;
}

bare_status bare_tx_json(bare_tx *transaction, const char *sql, const bare_value *values,
                         size_t count, char **out, size_t *length)
{
    if (!out) return BARE_INVALID;
    *out = NULL;
    if (length) *length = 0;
    json_rows json = {.doc = yyjson_mut_doc_new(NULL)};
    if (!json.doc || !(json.rows = yyjson_mut_arr(json.doc))) {
        yyjson_mut_doc_free(json.doc);
        return BARE_INTERNAL;
    }
    yyjson_mut_doc_set_root(json.doc, json.rows);
    bare_status status = bare_tx_query(transaction, sql, values, count, json_row, &json);
    if (status == BARE_OK) {
        size_t size = 0;
        *out = yyjson_mut_write(json.doc, YYJSON_WRITE_INF_AND_NAN_AS_NULL, &size);
        if (!*out) status = BARE_INVALID; /* Invalid UTF-8 in TEXT. */
        else if (length) *length = size;
    }
    yyjson_mut_doc_free(json.doc);
    return status;
}

struct sqlite3 *bare_tx_sqlite(bare_tx *transaction)
{
    if (!transaction) return NULL;
    connection *conn = transaction->connection;
    if (!transaction->write && !conn->query_only) {
        /* Enforced when a statement runs, so a raw write cannot turn a read
         * snapshot into a write that skipped write admission. */
        if (transaction_control(transaction, "PRAGMA query_only=1") != SQLITE_OK) return NULL;
        conn->query_only = true;
    }
    return conn->sql;
}

bare_status bare_request_tx_finish(bare_request *request, bool commit)
{
    if (!request) return BARE_INVALID;
    bare_tx *transaction = request->tx;
    if (!transaction) return BARE_OK;
    if (commit) return bare_tx_commit(transaction);
    bare_tx_rollback(transaction);
    return BARE_OK;
}

static bare_response *end_request_tx(bare_request *request, bare_response *response)
{
    if (!request->tx) return response;
    bool commit = response && response->code < 400;
    bare_status status = bare_request_tx_finish(request, commit);
    if (!commit || status == BARE_OK) return response;
    /* Nothing has been sent yet, so the failed commit decides the reply. */
    if (response->close) response->close(response->stream_context);
    bare_response *replacement = request->app->on_error ? request->app->on_error(request, status) : NULL;
    if (request->tx) bare_request_tx_finish(request, false);
    return replacement ? replacement : bare_error(request, status);
}

/* Ends the read and begins a write on the same connection. */
static bare_status upgrade(bare_tx *transaction)
{
    connection *conn = transaction->connection;
    bare_db *db = transaction->db;
    transaction_control(transaction, "ROLLBACK");
    clear_query_only(transaction);
    uint64_t until = bare_now_ms() + db->busy_ms;
    bare_status status = claim(db, transaction->request, true, until, conn, &conn);
    if (status == BARE_OK) {
        transaction->write = true;
        transaction->busy_until = until;
        transaction->changes = 0;
        int rc = transaction_control(transaction, "BEGIN IMMEDIATE");
        if (rc == SQLITE_OK) {
            sqlite3_set_last_insert_rowid(conn->sql, 0);
            return BARE_OK;
        }
        status = cancelled(transaction) ? BARE_CANCELLED : record_busy(db, result(rc));
    }
    release(transaction);
    return status;
}

bare_status bare_request_tx(bare_request *request, bare_db *db, bool write, bare_tx **out)
{
    if (!out) return BARE_INVALID;
    *out = NULL;
    if (!request || !db || (request->tx_db && request->tx_db != db)) return BARE_INVALID;
    bare_tx *transaction = request->tx;
    if (transaction && write && !transaction->write) {
        if (transaction->running) return BARE_INVALID;
        bare_status status = upgrade(transaction);
        if (status != BARE_OK) {
            request->tx = NULL;
            return status;
        }
    }
    if (!transaction) {
        bare_status status = begin(db, request, write, &transaction);
        if (status != BARE_OK) return status;
        transaction->owner = request;
        request->tx = transaction;
        request->tx_db = db;
        request->tx_end = end_request_tx;
    }
    *out = transaction;
    return BARE_OK;
}

static bare_status with_transaction(bare_db *db, const bare_request *request, bool write,
                                    bare_transaction callback, void *context)
{
    if (!callback) return BARE_INVALID;
    bare_tx *transaction;
    bare_status status = begin(db, request, write, &transaction);
    if (status != BARE_OK) return status;
    status = callback(transaction, context);
    if (status == BARE_OK) return bare_tx_commit(transaction);
    bare_tx_rollback(transaction);
    return status;
}

bare_status bare_db_read(bare_db *db, const bare_request *request,
                         bare_transaction callback, void *context)
{
    return with_transaction(db, request, false, callback, context);
}

bare_status bare_db_write(bare_db *db, const bare_request *request,
                          bare_transaction callback, void *context)
{
    return with_transaction(db, request, true, callback, context);
}

static bool checksum(const bare_migration *migration, char output[65])
{
    unsigned char digest[32];
    unsigned length = 0;
    const char *step = migration->step_version ? migration->step_version : "";
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    bool ok = ctx && EVP_DigestInit_ex(ctx, EVP_sha256(), NULL) == 1 &&
        EVP_DigestUpdate(ctx, migration->sql, strlen(migration->sql) + 1) == 1 &&
        EVP_DigestUpdate(ctx, step, strlen(step)) == 1 &&
        EVP_DigestFinal_ex(ctx, digest, &length) == 1 && length == sizeof(digest);
    EVP_MD_CTX_free(ctx);
    if (!ok) return false;
    for (unsigned i = 0; i < length; ++i) snprintf(output + i * 2, 3, "%02x", digest[i]);
    return true;
}

typedef struct {
    const bare_migration *migrations;
    char (*sums)[65];
    size_t count, applied;
    bool ledger_found;
} migration_state;

static bool value_equal(bare_value value, const char *expected)
{
    return value.type == BARE_TEXT && value.bytes.data &&
           strlen(expected) == value.bytes.len && !memcmp(value.bytes.data, expected, value.bytes.len);
}

static bare_status check_ledger_row(const bare_row *row, void *argument)
{
    migration_state *state = argument;
    size_t index = state->applied;
    if (index == state->count || !value_equal(bare_row_get(row, 0), state->migrations[index].id) ||
        !value_equal(bare_row_get(row, 1), state->sums[index])) return BARE_CONFLICT;
    ++state->applied;
    return BARE_OK;
}

static bare_status found_ledger(const bare_row *row, void *argument)
{
    (void)row;
    migration_state *state = argument;
    state->ledger_found = true;
    return BARE_OK;
}

static bare_status inspect_history(bare_tx *transaction, migration_state *state)
{
    state->applied = 0;
    state->ledger_found = false;
    bare_status status = bare_tx_query(transaction,
        "SELECT 1 FROM sqlite_schema WHERE type='table' AND name='bare_migrations'",
        NULL, 0, found_ledger, state);
    if (status == BARE_OK && state->ledger_found) {
        status = bare_tx_query(transaction, "SELECT id,sha256 FROM bare_migrations ORDER BY id",
                               NULL, 0, check_ledger_row, state);
    }
    return status;
}

static bare_status apply_one(bare_tx *transaction, const bare_migration *migration, const char *sum)
{
    connection *conn = transaction->connection;
    conn->migration_sql = true;
    bare_status status = result(sqlite3_exec(conn->sql, migration->sql, NULL, NULL, NULL));
    conn->migration_sql = false;
    if (status == BARE_OK && migration->data_step) status = migration->data_step(transaction);
    if (status != BARE_OK) return status;
    const bare_value values[] = {bare_text((bare_str){migration->id, strlen(migration->id)}),
                                 bare_text((bare_str){sum, strlen(sum)})};
    return bare_tx_exec(transaction, "INSERT INTO bare_migrations VALUES (?1,?2,unixepoch())",
                        values, 2, NULL);
}

bare_status bare_db_migrate(bare_db *db, const bare_migration *migrations, size_t count,
                            bare_migration_mode mode, bare_migration_observer observer, void *context)
{
    if (!db || (count && !migrations) || count > 4096 ||
        (unsigned)mode > BARE_MIGRATE_APPLY) return BARE_INVALID;
    char (*sums)[65] = calloc(count ? count : 1, sizeof(*sums));
    if (!sums) return BARE_INTERNAL;
    bare_status status = BARE_OK;
    for (size_t i = 0; i < count; ++i) {
        const bare_migration *m = &migrations[i];
        if (!m->id || !*m->id || !m->sql || (m->data_step && !m->step_version) ||
            (i && strcmp(migrations[i - 1].id, m->id) >= 0) || !checksum(m, sums[i])) {
            free(sums);
            return BARE_INVALID;
        }
    }
    migration_state state = {.migrations = migrations, .count = count, .sums = sums};
    for (;;) {
        bare_tx *transaction;
        status = begin(db, NULL, mode == BARE_MIGRATE_APPLY, &transaction);
        if (status != BARE_OK) break;
        status = inspect_history(transaction, &state);
        size_t index = state.applied;
        bool applying = mode == BARE_MIGRATE_APPLY && index < count;
        if (status == BARE_OK && applying) {
            if (!state.ledger_found) {
                status = bare_tx_exec(transaction,
                    "CREATE TABLE bare_migrations(id TEXT PRIMARY KEY, sha256 TEXT NOT NULL,"
                    " applied_at INTEGER NOT NULL) STRICT", NULL, 0, NULL);
            }
            if (status == BARE_OK) status = apply_one(transaction, &migrations[index], sums[index]);
        }
        if (status != BARE_OK) {
            bare_tx_rollback(transaction);
            break;
        }
        status = bare_tx_commit(transaction);
        if (status != BARE_OK) break;
        if (!applying) {
            if (observer && mode != BARE_MIGRATE_APPLY) {
                for (size_t i = mode == BARE_MIGRATE_PLAN ? index : 0; i < count; ++i)
                    observer(context, migrations[i].id, sums[i], i < index);
            }
            break;
        }
        if (observer) observer(context, migrations[index].id, sums[index], true);
    }
    free(sums);
    return status;
}

bare_status bare_db_backup(bare_db *db, const char *destination)
{
    if (!db || !destination || !*destination) return BARE_INVALID;
    int fd = open(destination, O_CREAT | O_EXCL | O_CLOEXEC | O_WRONLY, 0600);
    if (fd < 0) return errno == EEXIST ? BARE_CONFLICT : BARE_IO;
    close(fd);
    bare_tx *source;
    bare_status status = bare_tx_begin_read(db, NULL, &source);
    if (status != BARE_OK) {
        unlink(destination);
        return status;
    }
    sqlite3 *target = NULL;
    int rc = sqlite3_open_v2(destination, &target, SQLITE_OPEN_READWRITE | SQLITE_OPEN_NOMUTEX, NULL);
    if (rc == SQLITE_OK) {
        sqlite3_backup *backup = sqlite3_backup_init(target, "main", source->connection->sql, "main");
        if (!backup) rc = sqlite3_errcode(target);
        else {
            uint64_t until = bare_now_ms() + 30000;
            do {
                rc = sqlite3_backup_step(backup, 128);
                if (rc == SQLITE_BUSY || rc == SQLITE_LOCKED) pause_one_ms();
            } while ((rc == SQLITE_OK || rc == SQLITE_BUSY || rc == SQLITE_LOCKED) &&
                     bare_now_ms() < until);
            int finish = sqlite3_backup_finish(backup);
            if (rc == SQLITE_DONE && finish != SQLITE_OK) rc = finish;
            else if (rc == SQLITE_OK) rc = SQLITE_BUSY;
        }
    }
    if (target) sqlite3_close(target);
    bare_tx_rollback(source);
    status = result(rc);
    if (status != BARE_OK) unlink(destination);
    return status;
}

bare_status bare_db_checkpoint(bare_db *db, bare_checkpoint *out)
{
    if (!out) return BARE_INVALID;
    *out = (bare_checkpoint){.frames = -1, .checkpointed = -1};
    bare_tx *transaction;
    bare_status status = acquire(db, NULL, true, &transaction);
    if (status != BARE_OK) return status;
    uint64_t start = bare_now_ms();
    int rc = sqlite3_wal_checkpoint_v2(transaction->connection->sql, "main", SQLITE_CHECKPOINT_PASSIVE,
                                       &out->frames, &out->checkpointed);
    out->elapsed_ms = bare_now_ms() - start;
    release(transaction);
    return result(rc);
}

const char *bare_db_version(void) { return sqlite3_libversion(); }
