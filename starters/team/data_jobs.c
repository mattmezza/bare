#include "data_jobs.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum { EXPORT_AGE = 7 * 86400, EXPORT_ROWS = 50000, EXPORT_BYTES = 16 * 1024 * 1024,
       RETENTION_BATCH = 128 };

typedef struct {
    char workspace[41];
    char id[65];
    int64_t user, now;
    bool ready;
} archive;

static bool export_id(const char *id)
{
    return strlen(id) == 64 && strspn(id, "0123456789abcdef") == 64;
}

static int archive_directory(const char *path)
{
    struct stat info;
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd >= 0 && (fstat(fd, &info) || info.st_uid != geteuid() || (info.st_mode & 0077))) {
        close(fd);
        return -1;
    }
    return fd;
}

static void filename(char name[80], const char *id, unsigned attempt)
{
    if (attempt) snprintf(name, 80, "%s.%u.tmp", id, attempt);
    else snprintf(name, 80, "%s.ndjson", id);
}

static bare_status enqueue(bare_tx *tx, const char *kind, bare_str payload, int64_t now)
{
    return bare_job_enqueue(tx, &(bare_job_input){.kind = app_string(kind), .payload = payload,
        .locale = BARE_STR("en"), .available_at = now, .max_attempts = 5});
}

static bare_status request_export(bare_tx *tx, void *context)
{
    archive *export = context;
    const bare_value values[] = {bare_text(app_string(export->id)), bare_text(app_string(export->workspace)),
        bare_i64(export->user), bare_i64(export->now + EXPORT_AGE)};
    int64_t changed = 0;
    bare_status status = bare_tx_exec(tx,
        "INSERT INTO workspace_exports(id,workspace,requested_by,expires_at)"
        " SELECT ?1,?2,?3,?4 WHERE EXISTS(SELECT 1 FROM memberships"
        " WHERE workspace=?2 AND user_id=?3 AND role='owner')", values, 4, &changed);
    if (status != BARE_OK) return status;
    return changed ? enqueue(tx, APP_EXPORT_JOB, app_string(export->id), export->now) : BARE_NOT_FOUND;
}

static bare_status capture_record(const bare_row *row, void *context)
{
    archive *export = context;
    export->ready = bare_row_get(row, 1).i64 != 0;
    return app_copy_column(row, 0, export->workspace, sizeof(export->workspace));
}

static bare_status find_export(bare_tx *tx, void *context)
{
    archive *export = context;
    export->workspace[0] = 0;
    const bare_value values[] = {bare_text(app_string(export->id)), bare_i64(export->now), bare_i64(export->user)};
    bare_status status = bare_tx_query(tx,
        "SELECT e.workspace,e.ready FROM workspace_exports e JOIN memberships m"
        " ON m.workspace=e.workspace AND m.user_id=e.requested_by AND m.role='owner'"
        " WHERE e.id=?1 AND e.expires_at>?2 AND (?3=0 OR e.requested_by=?3)",
        values, 3, capture_record, export);
    return status == BARE_OK && !export->workspace[0] ? BARE_NOT_FOUND : status;
}

static bool write_all(int fd, const char *data, size_t length)
{
    while (length) {
        ssize_t count = write(fd, data, length);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        length -= (size_t)count;
        data += count;
    }
    return true;
}

typedef struct {
    archive *archive;
    int fd;
    size_t rows, bytes;
} archive_writer;

static bare_status write_record(const bare_row *row, void *context)
{
    archive_writer *writer = context;
    bare_str record = bare_row_get(row, 0).bytes;
    if (++writer->rows > EXPORT_ROWS || !record.data || record.len >= EXPORT_BYTES - writer->bytes)
        return BARE_TOO_LARGE;
    writer->bytes += record.len + 1;
    return write_all(writer->fd, record.data, record.len) && write_all(writer->fd, "\n", 1) ? BARE_OK : BARE_IO;
}

static bare_status write_snapshot(bare_tx *tx, void *context)
{
    archive_writer *writer = context;
    bare_status status = find_export(tx, writer->archive);
    if (status != BARE_OK) return status;
    const bare_value values[] = {bare_text(app_string(writer->archive->workspace)), bare_i64(EXPORT_ROWS + 1)};
    status = bare_tx_query(tx,
        "SELECT json_object('type','issue','issue_id',slug,'title',title,"
        " 'private',json(CASE private WHEN 1 THEN 'true' ELSE 'false' END),'status',status,'priority',priority)"
        " FROM issues WHERE workspace=?1 ORDER BY slug LIMIT ?2",
        values, 2, write_record, writer);
    if (status != BARE_OK) return status;
    return bare_tx_query(tx,
        "SELECT json_object('type','file','file_id',slug,'bytes',bytes)"
        " FROM workspace_files WHERE workspace=?1 ORDER BY slug LIMIT ?2",
        values, 2, write_record, writer);
}

static bare_status mark_ready(bare_tx *tx, void *context)
{
    archive *export = context;
    bare_status status = find_export(tx, export);
    if (status != BARE_OK || export->ready) return status;
    bare_value id = bare_text(app_string(export->id));
    return bare_tx_exec(tx, "UPDATE workspace_exports SET ready=1 WHERE id=?1", &id, 1, NULL);
}

static bare_status render_export(app_state *app, int directory, const bare_job *job)
{
    if (!export_id(job->payload) || !job->attempt || job->attempt > 30) return BARE_INVALID;
    archive export = {.now = app_now(app)};
    memcpy(export.id, job->payload, sizeof(export.id));
    bare_status status = bare_db_read(app->db, NULL, find_export, &export);
    if (status == BARE_NOT_FOUND) return BARE_OK;
    if (status != BARE_OK || export.ready) return status;

    char target[80], temporary[80];
    filename(target, export.id, 0);
    filename(temporary, export.id, job->attempt);
    int fd = openat(directory, temporary, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0600);
    if (fd < 0) return BARE_IO;
    archive_writer writer = {.archive = &export, .fd = fd};
    status = bare_db_read(app->db, NULL, write_snapshot, &writer);
    if (status == BARE_OK && fsync(fd)) status = BARE_IO;
    if (close(fd) && status == BARE_OK) status = BARE_IO;

    bool published = false;
    if (status == BARE_OK) {
        export.now = app_now(app);
        status = bare_db_read(app->db, NULL, find_export, &export);
    }
    if (status == BARE_OK) {
        if (linkat(directory, temporary, directory, target, 0) == 0) published = true;
        else if (errno != EEXIST) status = BARE_IO;
        if (status == BARE_OK && fsync(directory)) status = BARE_IO;
    }
    unlinkat(directory, temporary, 0);
    if (status == BARE_OK) {
        export.now = app_now(app);
        status = bare_db_write(app->db, NULL, mark_ready, &export);
    }
    if (status == BARE_NOT_FOUND && published) {
        if (unlinkat(directory, target, 0) && errno != ENOENT) return BARE_IO;
        if (fsync(directory)) return BARE_IO;
    }
    return status == BARE_NOT_FOUND ? BARE_OK : status;
}

typedef struct {
    int64_t now;
    char ids[RETENTION_BATCH][65];
    size_t count;
    bool more;
} retention;

static bare_status expired_archive(const bare_row *row, void *context)
{
    retention *batch = context;
    if (batch->count == RETENTION_BATCH) return BARE_INTERNAL;
    return app_copy_column(row, 0, batch->ids[batch->count++], 65);
}

static bare_status prune_credentials(bare_tx *tx, void *context)
{
    retention *batch = context;
    static const char *const statements[] = {
        "DELETE FROM sessions WHERE digest IN (SELECT digest FROM sessions WHERE expires_at<=?1 LIMIT ?2)",
        "DELETE FROM invitations WHERE digest IN (SELECT digest FROM invitations WHERE expires_at<=?1 LIMIT ?2)",
        "DELETE FROM api_tokens WHERE digest IN (SELECT digest FROM api_tokens WHERE expires_at<=?1 LIMIT ?2)",
        "DELETE FROM bare_idempotency WHERE rowid IN (SELECT rowid FROM bare_idempotency WHERE expires_at<=?1 LIMIT ?2)",
    };
    const bare_value values[] = {bare_i64(batch->now), bare_i64(RETENTION_BATCH)};
    for (size_t i = 0; i < sizeof(statements) / sizeof(*statements); ++i) {
        int64_t changed = 0;
        bare_status status = bare_tx_exec(tx, statements[i], values, 2, &changed);
        if (status != BARE_OK) return status;
        batch->more |= changed == RETENTION_BATCH;
    }
    return bare_tx_query(tx,
        "SELECT id FROM workspace_exports WHERE expires_at<=?1 ORDER BY expires_at,id LIMIT ?2",
        values, 2, expired_archive, batch);
}

static bare_status finish_retention(bare_tx *tx, void *context)
{
    retention *batch = context;
    for (size_t i = 0; i < batch->count; ++i) {
        const bare_value values[] = {bare_text(app_string(batch->ids[i])), bare_i64(batch->now)};
        bare_status status = bare_tx_exec(tx, "DELETE FROM workspace_exports WHERE id=?1 AND expires_at<=?2",
                                         values, 2, NULL);
        if (status != BARE_OK) return status;
    }
    return batch->more || batch->count == RETENTION_BATCH ?
        enqueue(tx, APP_RETENTION_JOB, (bare_str){0}, batch->now) : BARE_OK;
}

static bare_status prune(app_state *app, int directory)
{
    retention batch = {.now = app_now(app)};
    bare_status status = bare_db_write(app->db, NULL, prune_credentials, &batch);
    if (status != BARE_OK) return status;
    for (size_t i = 0; i < batch.count; ++i) {
        if (!export_id(batch.ids[i])) return BARE_INVALID;
        for (unsigned attempt = 0; attempt <= 30; ++attempt) {
            char name[80];
            filename(name, batch.ids[i], attempt);
            if (unlinkat(directory, name, 0) && errno != ENOENT) return BARE_IO;
        }
    }
    if (batch.count && fsync(directory)) return BARE_IO;
    return bare_db_write(app->db, NULL, finish_retention, &batch);
}

bare_status app_data_job(app_state *app, const char *path, const bare_job *job)
{
    int directory = archive_directory(path);
    if (directory < 0) return BARE_IO;
    bare_status status = !strcmp(job->kind, APP_EXPORT_JOB) ?
        render_export(app, directory, job) : prune(app, directory);
    close(directory);
    return status;
}

static bare_status submit_retention(bare_tx *tx, void *context)
{
    return enqueue(tx, APP_RETENTION_JOB, (bare_str){0}, *(int64_t *)context);
}

static bare_status print_export_job(const bare_row *row, void *context)
{
    bool *found = context;
    bare_str state = bare_row_get(row, 0).bytes;
    *found = true;
    return printf("%.*s\n", (int)state.len, state.data) < 0 ? BARE_IO : BARE_OK;
}

static bare_status export_status(bare_tx *tx, void *context)
{
    archive *export = context;
    bare_status status = find_export(tx, export);
    if (status != BARE_OK) return status;
    if (export->ready) return puts("ready") < 0 ? BARE_IO : BARE_OK;
    bare_value id = bare_text(app_string(export->id));
    bool found = false;
    status = bare_tx_query(tx, "SELECT state FROM bare_jobs WHERE kind='workspace_export' AND payload=?1",
                           &id, 1, print_export_job, &found);
    return status == BARE_OK && !found ? BARE_INTERNAL : status;
}

static bare_status export_read(app_state *app, const char *path, archive *export)
{
    bare_status status = bare_db_read(app->db, NULL, find_export, export);
    if (status != BARE_OK) return status;
    if (!export->ready) return BARE_CONFLICT;
    int directory = archive_directory(path);
    if (directory < 0) return BARE_IO;
    char name[80];
    filename(name, export->id, 0);
    int fd = openat(directory, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    close(directory);
    if (fd < 0) return BARE_IO;
    struct stat info;
    status = fstat(fd, &info) || !S_ISREG(info.st_mode) || info.st_size > EXPORT_BYTES ? BARE_IO : BARE_OK;
    char buffer[8192];
    while (status == BARE_OK) {
        ssize_t count = read(fd, buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR) continue;
        if (!count) break;
        if (count < 0 || !write_all(STDOUT_FILENO, buffer, (size_t)count)) status = BARE_IO;
    }
    close(fd);
    return status;
}

bare_status app_data_command(app_state *app, const char *directory, int argc, char **argv)
{
    int64_t now = app_now(app);
    if (argc == 3 && !strcmp(argv[1], "retention") && !strcmp(argv[2], "enqueue"))
        return bare_db_write(app->db, NULL, submit_retention, &now);
    if (argc != 5 || strcmp(argv[1], "export") || now < 0 || now > INT64_MAX - EXPORT_AGE ||
        !*argv[4] || strspn(argv[4], "0123456789") != strlen(argv[4])) return BARE_INVALID;
    errno = 0;
    intmax_t user = strtoimax(argv[4], NULL, 10);
    if (errno || user <= 0 || user > INT64_MAX) return BARE_INVALID;
    archive export = {.now = now, .user = (int64_t)user};
    if ((!strcmp(argv[2], "read") || !strcmp(argv[2], "status")) && export_id(argv[3])) {
        memcpy(export.id, argv[3], sizeof(export.id));
        if (!strcmp(argv[2], "read")) return export_read(app, directory, &export);
        return bare_db_read(app->db, NULL, export_status, &export);
    }
    if (strcmp(argv[2], "request") || !app_slug(app_string(argv[3]))) return BARE_INVALID;
    memcpy(export.workspace, argv[3], strlen(argv[3]) + 1);
    bare_status status = app_secret(export.id);
    if (status == BARE_OK) status = bare_db_write(app->db, NULL, request_export, &export);
    if (status == BARE_OK) puts(export.id);
    return status;
}
