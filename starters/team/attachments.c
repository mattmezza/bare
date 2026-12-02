#include "attachments.h"
#include "audit.h"
#include "bare_image.h"
#include "storage_jobs.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    bare_str workspace, slug, key;
    int64_t bytes, now;
    bool found, remote, thumbnails, approved;
    bare_thumbnail image;
} attachment;

static bare_status review_row(const bare_row *row, void *unused)
{
    (void)unused;
    bare_str slug = bare_row_get(row, 0).bytes, id = bare_row_get(row, 1).bytes;
    if (!app_slug(slug) || id.len != 64) return BARE_INTERNAL;
    return printf("%.*s\t%.*s\t%" PRId64 "\n",
        (int)slug.len, slug.data, (int)id.len, id.data, bare_row_get(row, 2).i64) < 0 ? BARE_IO : BARE_OK;
}

static bare_status review_list(bare_tx *tx, void *context)
{
    const attachment *file = context;
    const bare_value values[] = {bare_text(file->workspace), bare_text(file->slug)};
    return bare_tx_query(tx,
        "SELECT slug,storage_key,bytes FROM workspace_files WHERE workspace=?1 AND slug>?2"
        " AND review_state='pending' ORDER BY slug LIMIT 100", values, 2, review_row, NULL);
}

static bare_status lookup_row(const bare_row *row, void *context)
{
    attachment *file = context;
    file->found = true;
    file->bytes = bare_row_get(row, 0).i64;
    file->remote = app_equals(bare_row_get(row, 1).bytes, "s3");
    return file->bytes > 0 && file->bytes <= APP_UPLOAD_LIMIT ? BARE_OK : BARE_INTERNAL;
}

static bare_status find_pending(bare_tx *tx, void *context)
{
    attachment *file = context;
    const bare_value values[] = {bare_text(file->workspace), bare_text(file->slug), bare_text(file->key)};
    return bare_tx_query(tx, "SELECT bytes,backend FROM workspace_files WHERE workspace=?1 AND slug=?2"
                         " AND storage_key=?3 AND review_state='pending'", values, 3, lookup_row, file);
}

static bare_status copy_to_stdout(int fd)
{
    char bytes[8192];
    for (;;) {
        ssize_t count = read(fd, bytes, sizeof(bytes));
        if (count == 0) return fflush(stdout) ? BARE_IO : BARE_OK;
        if (count < 0 && errno == EINTR) continue;
        if (count < 0 || fwrite(bytes, 1, (size_t)count, stdout) != (size_t)count) return BARE_IO;
    }
}

static bare_status inspect_attachment(app_state *app, attachment *file)
{
    if (isatty(STDOUT_FILENO)) {
        fputs("Redirect the quarantined attachment to a private file or a scanner.\n", stderr);
        return BARE_INVALID;
    }
    bare_status status = bare_db_read(app->db, NULL, find_pending, file);
    if (status != BARE_OK || !file->found) return status == BARE_OK ? BARE_NOT_FOUND : status;
    int fd;
    status = app_storage_file(app, NULL, file->remote, file->key, (size_t)file->bytes, &fd);
    if (status == BARE_OK) {
        status = copy_to_stdout(fd);
        close(fd);
    }
    return status;
}

static bare_status finish_review(bare_tx *tx, void *context)
{
    const attachment *file = context;
    bool queued = file->approved && file->thumbnails;
    const bare_value values[] = {bare_text(file->workspace), bare_text(file->slug), bare_text(file->key),
        bare_text(file->approved ? BARE_STR("ready") : BARE_STR("rejected")),
        bare_text(queued ? BARE_STR("queued") : BARE_STR("none"))};
    int64_t changed = 0;
    bare_status status = bare_tx_exec(tx,
        "UPDATE workspace_files SET review_state=?4,preview_state=?5 WHERE workspace=?1 AND slug=?2"
        " AND storage_key=?3 AND review_state='pending'", values, 5, &changed);
    if (status != BARE_OK || !changed) return status == BARE_OK ? BARE_CONFLICT : status;
    if (queued)
        status = bare_job_enqueue(tx, &(bare_job_input){.kind = BARE_STR(APP_THUMBNAIL_JOB),
            .payload = file->key, .locale = BARE_STR("en"), .available_at = file->now, .max_attempts = 6});
    return status == BARE_OK ? app_audit(tx, file->now, 0, file->workspace,
        file->approved ? AUDIT_ATTACHMENT_APPROVED : AUDIT_ATTACHMENT_REJECTED, file->slug) : status;
}

bare_status app_attachments_command(app_state *app, int argc, char **argv)
{
    if (argc < 4 || !app_slug(app_string(argv[3]))) return BARE_INVALID;
    attachment file = {.workspace = app_string(argv[3]), .slug = BARE_STR("")};
    if ((argc == 4 || argc == 5) && !strcmp(argv[2], "list")) {
        if (argc == 5) {
            file.slug = app_string(argv[4]);
            if (!app_slug(file.slug)) return BARE_INVALID;
        }
        return bare_db_read(app->db, NULL, review_list, &file);
    }
    if (argc != 6) return BARE_INVALID;
    file.slug = app_string(argv[4]);
    file.key = app_string(argv[5]);
    if (!app_slug(file.slug) || file.key.len != 64 || strspn(argv[5], "0123456789abcdef") != 64)
        return BARE_INVALID;
    if (!strcmp(argv[2], "inspect")) return inspect_attachment(app, &file);
    file.approved = !strcmp(argv[2], "approve");
    if (!file.approved && strcmp(argv[2], "reject")) return BARE_INVALID;
    file.thumbnails = app->attachment_thumbnails;
    file.now = app_now(app);
    return bare_db_write(app->db, NULL, finish_review, &file);
}

static bare_status find_thumbnail_source(bare_tx *tx, void *context)
{
    attachment *file = context;
    const bare_value key = bare_text(file->key);
    return bare_tx_query(tx, "SELECT bytes,backend FROM workspace_files"
                         " WHERE storage_key=?1 AND review_state='ready' AND preview_state='queued'",
                         &key, 1, lookup_row, file);
}

static bare_status save_thumbnail(bare_tx *tx, void *context)
{
    const attachment *file = context;
    const bare_value values[] = {bare_text(file->key), {.type = BARE_BLOB, .bytes = file->image.png}};
    int64_t stored = 0;
    bare_status status = BARE_OK;
    if (file->image.png.data) {
        status = bare_tx_exec(tx,
            "INSERT INTO workspace_file_previews(workspace,slug,png)"
            " SELECT f.workspace,f.slug,?2 FROM workspace_files f"
            " WHERE f.storage_key=?1 AND f.review_state='ready' AND f.preview_state='queued'"
            " AND (SELECT count(*) FROM workspace_file_previews)<512"
            " AND (SELECT count(*) FROM workspace_file_previews WHERE workspace=f.workspace)<64",
            values, 2, &stored);
    }
    if (status != BARE_OK) return status;
    bare_str state = stored ? BARE_STR("ready") : file->image.png.data ? BARE_STR("capacity") : BARE_STR("unsupported");
    return bare_tx_exec(tx, "UPDATE workspace_files SET preview_state=?2"
        " WHERE storage_key=?1 AND preview_state='queued' AND review_state='ready'",
        (bare_value[]){values[0], bare_text(state)}, 2, NULL);
}

bare_status app_attachment_thumbnail(app_state *app, const bare_job *job)
{
    if (!bare_png_version()) return BARE_INVALID;
    attachment file = {.key = {job->payload, job->payload_size}};
    if (file.key.len != 64) return BARE_INVALID;
    bare_status status = bare_db_read(app->db, NULL, find_thumbnail_source, &file);
    if (status != BARE_OK || !file.found) return status;
    int fd;
    status = app_storage_file(app, NULL, file.remote, file.key, (size_t)file.bytes, &fd);
    if (status != BARE_OK) return status == BARE_NOT_FOUND ? BARE_IO : status;
    const bare_thumbnail_options options = {.edge = 192, .max_pixels = 24000000,
        .max_source = APP_UPLOAD_LIMIT, .max_output = APP_THUMBNAIL_LIMIT};
    status = bare_image_thumbnail(fd, &options, &file.image);
    close(fd);
    if (status == BARE_OK || status == BARE_BAD_INPUT || status == BARE_NOT_FOUND || status == BARE_TOO_LARGE)
        status = bare_db_write(app->db, NULL, save_thumbnail, &file);
    bare_thumbnail_destroy(&file.image);
    return status;
}
