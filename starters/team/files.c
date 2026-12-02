#include "app.h"
#include "attachments.h"
#include "bare_files.h"
#include "embedded.h"
#include "storage_jobs.h"
#include "workspace_controls.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <unistd.h>

typedef struct {
    char slug[41], key[65], review[9], preview[12];
    int64_t author, bytes;
    bool remote;
} file_record;

typedef struct {
    const actor *identity;
    bare_str workspace, slug;
    file_record record;
    int64_t now;
} file_query;

static bare_status record_row(const bare_row *row, void *context)
{
    file_record *record = context;
    bare_status status = app_copy_column(row, 0, record->key, sizeof(record->key));
    record->author = bare_row_get(row, 1).i64;
    record->bytes = bare_row_get(row, 2).i64;
    record->remote = app_equals(bare_row_get(row, 3).bytes, "s3");
    if (status == BARE_OK) status = app_copy_column(row, 4, record->review, sizeof(record->review));
    if (status == BARE_OK) status = app_copy_column(row, 5, record->preview, sizeof(record->preview));
    return status;
}

static bare_status find_record(bare_tx *tx, file_query *query)
{
    const bare_value values[] = {bare_text(query->workspace), bare_text(query->slug)};
    bare_status status = bare_tx_query(tx, "SELECT storage_key,author_id,bytes,backend,review_state,preview_state FROM workspace_files"
                                     " WHERE workspace=?1 AND slug=?2", values, 2, record_row, &query->record);
    return status == BARE_OK && !query->record.author ? BARE_NOT_FOUND : status;
}

static bare_status load_record(bare_tx *tx, void *context)
{
    file_query *query = context;
    workspace_role role;
    bare_status status = app_membership(tx, query->identity, query->workspace, &role);
    return status == BARE_OK ? find_record(tx, query) : status;
}

static bare_status create_record(bare_tx *tx, void *context)
{
    file_query *query = context;
    workspace_role role;
    bare_status status = app_membership(tx, query->identity, query->workspace, &role);
    if (status == BARE_OK) status = app_quota_file(tx, query->workspace, query->record.bytes);
    if (status != BARE_OK) return status;
    const bare_value values[] = {bare_text(query->workspace), bare_text(query->slug),
        bare_text(app_string(query->record.key)), bare_i64(query->identity->user_id), bare_i64(query->record.bytes),
        bare_text(app_string(query->record.remote ? "s3" : "local")), bare_text(app_string(query->record.review))};
    status = bare_tx_exec(tx, "INSERT INTO workspace_files(workspace,slug,storage_key,author_id,bytes,backend,review_state)"
                          " VALUES(?1,?2,?3,?4,?5,?6,?7)", values, 7, NULL);
    if (status == BARE_OK && query->record.remote)
        status = app_storage_cancel_cleanup(tx, app_string(query->record.key));
    return status;
}

static bare_status check_create(bare_tx *tx, void *context)
{
    file_query *query = context;
    workspace_role role;
    bare_status status = app_membership(tx, query->identity, query->workspace, &role);
    if (status != BARE_OK) return status;
    status = find_record(tx, query);
    if (status == BARE_OK) return BARE_CONFLICT;
    return status == BARE_NOT_FOUND ? app_quota_file(tx, query->workspace, query->record.bytes) : status;
}

static bool can_remove(const actor *identity, workspace_role role, int64_t author)
{
    return role >= ROLE_ADMIN || identity->user_id == author;
}

static bare_status remove_record(bare_tx *tx, void *context)
{
    file_query *query = context;
    workspace_role role;
    bare_status status = app_membership(tx, query->identity, query->workspace, &role);
    if (status == BARE_OK) status = find_record(tx, query);
    if (status != BARE_OK) return status;
    if (!can_remove(query->identity, role, query->record.author)) return BARE_NOT_FOUND;
    const bare_value values[] = {bare_text(query->workspace), bare_text(query->slug)};
    status = bare_tx_exec(tx, "DELETE FROM workspace_files WHERE workspace=?1 AND slug=?2", values, 2, NULL);
    if (status == BARE_OK && query->record.remote)
        status = app_storage_enqueue_delete(tx, app_string(query->record.key), query->now);
    return status;
}

static bare_status file_request(bare_request *request, const app_state *app, file_query *query)
{
    if (!app_files_enabled(app)) return BARE_NOT_FOUND;
    file_input input;
    bare_status status = file_input_bind(request, &input);
    if (status != BARE_OK || !app_slug(input.file_id)) return BARE_BAD_INPUT;
    *query = (file_query){.identity = bare_request_actor(request), .workspace = input.workspace_id,
                         .slug = input.file_id, .now = app_now(app)};
    return BARE_OK;
}

static bare_response *metadata(bare_request *request, const file_query *query)
{
    file_output result = {.workspace_id = query->workspace, .file_id = query->slug, .bytes = query->record.bytes,
        .review = app_string(query->record.review), .preview = app_string(query->record.preview)};
    return bare_json(request, &file_output_spec, &result);
}

bare_response *files_show(bare_request *request)
{
    app_state *app = bare_request_app_context(request);
    file_query query;
    bare_status status = file_request(request, app, &query);
    if (status == BARE_OK) status = bare_db_read(app->db, request, load_record, &query);
    return status == BARE_OK ? metadata(request, &query) : bare_error(request, status);
}

static void remove_blob(app_state *app, bare_str key)
{
    bare_status status = bare_local_blob_remove(app->files, key);
    if (status != BARE_OK && status != BARE_NOT_FOUND)
        fputs("Unable to remove a detached workspace file. Inspect the storage volume.\n", stderr);
}

static bare_status reserve_remote_upload(bare_tx *tx, void *context)
{
    file_query *query = context;
    return app_storage_enqueue_delete(tx, app_string(query->record.key), query->now + 120);
}

static bare_status upload_contents(bare_request *request, const bare_part *part,
                                   const bare_blob_driver *storage, bare_str key)
{
    return part ? bare_part_to_blob(part, storage, key) : bare_upload_to_blob(request, storage, key);
}

static bare_status upload_remote(bare_request *request, app_state *app, file_query *query, const bare_part *part)
{
    if (!app_storage_admit(app)) return BARE_BUSY;
    bare_status status = bare_db_write(app->db, request, reserve_remote_upload, query);
    if (status == BARE_OK) {
        status = upload_contents(request, part, &app->s3, app_string(query->record.key));
        if (status == BARE_FORBIDDEN || status == BARE_NOT_FOUND) status = BARE_IO;
    }
    app_storage_release(app);
    return status == BARE_OK ? bare_db_write(app->db, request, create_record, query) : status;
}

static bare_status publish_upload(bare_request *request, app_state *app, file_query *query,
                                  const bare_part *part)
{
    bare_str media = bare_request_header(request, "Content-Type");
    if (!part && (media.len != 24 || strncasecmp(media.data, "application/octet-stream", 24)))
        return BARE_BAD_INPUT;
    size_t bytes = part ? bare_part_size(part) : bare_upload_size(request);
    if (!bytes) return BARE_BAD_INPUT;
    if (bytes > APP_UPLOAD_LIMIT) return BARE_TOO_LARGE;
    query->record.bytes = (int64_t)bytes;
    bare_status status = bare_db_read(app->db, request, check_create, query);
    if (status == BARE_OK) status = app_secret(query->record.key);
    if (status != BARE_OK) return status;
    snprintf(query->record.review, sizeof(query->record.review), "%s", app->attachment_review ? "pending" : "ready");
    memcpy(query->record.preview, "none", 5);
    if (app->s3.put) {
        query->record.remote = true;
        return upload_remote(request, app, query, part);
    }
    bare_str key = app_string(query->record.key);
    bare_blob_driver storage = bare_local_blobs_interface(app->files);
    status = upload_contents(request, part, &storage, key);
    if (status == BARE_OK) status = bare_db_write(app->db, request, create_record, query);
    if (status != BARE_OK) remove_blob(app, key);
    return status;
}

bare_response *files_create(bare_request *request)
{
    app_state *app = bare_request_app_context(request);
    file_query query;
    bare_status status = file_request(request, app, &query);
    if (status == BARE_OK) status = publish_upload(request, app, &query, NULL);
    return status == BARE_OK ? metadata(request, &query) : bare_error(request, status);
}

bare_response *files_download(bare_request *request)
{
    app_state *app = bare_request_app_context(request);
    file_query query;
    bare_status status = file_request(request, app, &query);
    if (status == BARE_OK) status = bare_db_read(app->db, request, load_record, &query);
    int fd;
    if (status == BARE_OK && strcmp(query.record.review, "ready")) status = BARE_NOT_FOUND;
    if (status == BARE_OK) {
        status = app_storage_file(app, request, query.record.remote, app_string(query.record.key),
                                  (size_t)query.record.bytes, &fd);
        if (query.record.remote && (status == BARE_FORBIDDEN || status == BARE_NOT_FOUND)) status = BARE_IO;
    }
    if (status != BARE_OK) return bare_error(request, status);
    char name[45], etag[67];
    snprintf(name, sizeof(name), "%.*s.bin", (int)query.slug.len, query.slug.data);
    snprintf(etag, sizeof(etag), "\"%s\"", query.record.key);
    return bare_file_reply(request, fd, &(bare_file_options){.attachment = name, .etag = etag});
}

typedef struct { file_query file; int fd; } preview_query;

static bare_status copy_preview(const bare_row *row, void *context)
{
    preview_query *query = context;
    bare_str png = bare_row_get(row, 0).bytes;
    bare_status status = app_copy_column(row, 1, query->file.record.key, sizeof(query->file.record.key));
    if (status != BARE_OK) return status;
    if (!png.len || png.len > APP_THUMBNAIL_LIMIT) return BARE_INTERNAL;
    query->fd = memfd_create("bare-preview", MFD_CLOEXEC);
    if (query->fd < 0) return BARE_IO;
    while (png.len) {
        ssize_t written = write(query->fd, png.data, png.len);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) return BARE_IO;
        png.len -= (size_t)written;
        png.data += written;
    }
    return BARE_OK;
}

static bare_status load_preview(bare_tx *tx, void *context)
{
    preview_query *query = context;
    const file_query *file = &query->file;
    workspace_role role;
    bare_status status = app_membership(tx, file->identity, file->workspace, &role);
    if (status != BARE_OK) return status;
    const bare_value values[] = {bare_text(file->workspace), bare_text(file->slug)};
    return bare_tx_query(tx,
        "SELECT p.png,f.storage_key FROM workspace_file_previews p"
        " JOIN workspace_files f ON f.workspace=p.workspace AND f.slug=p.slug"
        " WHERE p.workspace=?1 AND p.slug=?2 AND f.review_state='ready' AND f.preview_state='ready'",
        values, 2, copy_preview, query);
}

bare_response *files_preview(bare_request *request)
{
    app_state *app = bare_request_app_context(request);
    preview_query query = {.fd = -1};
    bare_status status = file_request(request, app, &query.file);
    if (status == BARE_OK) status = bare_db_read(app->db, request, load_preview, &query);
    if (status == BARE_OK && query.fd < 0) status = BARE_NOT_FOUND;
    if (status != BARE_OK) {
        if (query.fd >= 0) close(query.fd);
        return bare_error(request, status);
    }
    char etag[76];
    snprintf(etag, sizeof(etag), "\"png-%s\"", query.file.record.key);
    return bare_file_reply(request, query.fd, &(bare_file_options){.content_type = "image/png", .etag = etag});
}

static bare_status delete_blob(bare_request *request, app_state *app, file_query *query)
{
    bare_status status = bare_db_write(app->db, request, remove_record, query);
    if (status == BARE_OK && !query->record.remote) remove_blob(app, app_string(query->record.key));
    return status;
}

bare_response *files_delete(bare_request *request)
{
    app_state *app = bare_request_app_context(request);
    file_query query;
    bare_status status = file_request(request, app, &query);
    if (status == BARE_OK) status = delete_blob(request, app, &query);
    if (status != BARE_OK) return bare_error(request, status);
    health_output output = {.status = BARE_STR("deleted")};
    return bare_json(request, &health_output_spec, &output);
}

typedef struct {
    const actor *identity;
    file_list_input input;
    file_record records[50];
    size_t count;
    workspace_role role;
} listing;

static bare_status list_row(const bare_row *row, void *context)
{
    listing *list = context;
    if (list->count >= sizeof(list->records) / sizeof(*list->records)) return BARE_INTERNAL;
    file_record *record = &list->records[list->count++];
    record->bytes = bare_row_get(row, 1).i64;
    record->author = bare_row_get(row, 2).i64;
    bare_status status = app_copy_column(row, 0, record->slug, sizeof(record->slug));
    if (status == BARE_OK) status = app_copy_column(row, 3, record->review, sizeof(record->review));
    if (status == BARE_OK) status = app_copy_column(row, 4, record->preview, sizeof(record->preview));
    return status;
}

static bare_status load_list(bare_tx *tx, void *context)
{
    listing *list = context;
    bare_status status = app_membership(tx, list->identity, list->input.workspace_id, &list->role);
    if (status != BARE_OK) return status;
    const bare_value values[] = {bare_text(list->input.workspace_id),
        bare_text(list->input.has_after ? list->input.after : BARE_STR("")), bare_i64(list->input.limit)};
    return bare_tx_query(tx, "SELECT slug,bytes,author_id,review_state,preview_state FROM workspace_files WHERE workspace=?1 AND slug>?2"
                         " ORDER BY slug LIMIT ?3", values, 3, list_row, list);
}

static bare_status list_files(bare_request *request, listing *list)
{
    app_state *app = bare_request_app_context(request);
    if (!app_files_enabled(app)) return BARE_NOT_FOUND;
    list->identity = bare_request_actor(request);
    bare_status status = file_list_input_bind(request, &list->input);
    if (status != BARE_OK) return status;
    if (!list->input.has_limit) list->input.limit = 25;
    return bare_db_read(app->db, request, load_list, list);
}

bare_response *files_list(bare_request *request)
{
    listing list = {0};
    bare_status status = list_files(request, &list);
    if (status != BARE_OK) return bare_error(request, status);
    file_output output[50];
    for (size_t i = 0; i < list.count; ++i) {
        output[i] = (file_output){.workspace_id = list.input.workspace_id,
            .file_id = app_string(list.records[i].slug), .bytes = list.records[i].bytes,
            .review = app_string(list.records[i].review), .preview = app_string(list.records[i].preview)};
    }
    return bare_json_list(request, &file_output_spec, output, list.count);
}

#ifndef BARE_API_ONLY
#define FIELD(key, text) {.name = (key), .value = (text)}
#define MARKUP(key, text) {.name = (key), .value = (text), .trusted_html = true}
#define COUNT(array) (sizeof(array) / sizeof(*(array)))

static bare_status file_row(bare_request *request, const listing *list, const file_record *record,
                            bare_str *out)
{
    bare_str slug = app_string(record->slug);
    if (!app_slug(slug)) return BARE_INTERNAL;
    bare_str workspace = list->input.workspace_id;
    bare_str controls = {0};
    if (can_remove(list->identity, list->role, record->author)) {
        const bare_html_field fields[] = {FIELD("workspace", workspace), FIELD("file", slug),
            FIELD("csrf", app_string(list->identity->csrf))};
        bare_status status = web_view(request, "file_delete", fields, COUNT(fields), &controls);
        if (status != BARE_OK) return status;
    }
    bare_str download = {0}, preview = {0};
    if (!strcmp(record->review, "ready")) {
        const bare_html_field links[] = {FIELD("workspace", workspace), FIELD("file", slug)};
        bare_status status = web_view(request, "file_download_link", links, COUNT(links), &download);
        if (status == BARE_OK && !strcmp(record->preview, "ready"))
            status = web_view(request, "file_preview", links, COUNT(links), &preview);
        if (status != BARE_OK) return status;
    }
    char bytes[24];
    snprintf(bytes, sizeof(bytes), "%" PRId64, record->bytes);
    const bare_html_field fields[] = {FIELD("workspace", workspace), FIELD("file", slug),
        FIELD("bytes", app_string(bytes)), MARKUP("controls", controls),
        MARKUP("download", download), MARKUP("preview", preview),
        FIELD("state", download.len ? BARE_STR("") : slug),
        FIELD("label", download.len ? BARE_STR("") :
            app_string(!strcmp(record->review, "pending") ? "Pending review" : "Rejected"))};
    return web_view(request, "file_row", fields, COUNT(fields), out);
}

static bare_status file_rows(bare_request *request, const listing *list, bare_str *out)
{
    bare_str rows[COUNT(list->records)];
    size_t length = 0;
    for (size_t i = 0; i < list->count; ++i) {
        bare_status status = file_row(request, list, &list->records[i], &rows[i]);
        if (status != BARE_OK) return status;
        if (rows[i].len > SIZE_MAX - length) return BARE_TOO_LARGE;
        length += rows[i].len;
    }
    if (!length) return BARE_OK;
    char *data = bare_request_alloc(request, length);
    if (!data) return BARE_INTERNAL;
    char *cursor = data;
    for (size_t i = 0; i < list->count; ++i) {
        memcpy(cursor, rows[i].data, rows[i].len);
        cursor += rows[i].len;
    }
    *out = (bare_str){data, length};
    return BARE_OK;
}

bare_response *web_files(bare_request *request)
{
    listing list = {0};
    bare_status status = list_files(request, &list);
    bare_str rows = {0}, next = {0};
    if (status == BARE_OK) status = file_rows(request, &list, &rows);
    if (status != BARE_OK) return web_error(request, status);
    bare_str workspace = list.input.workspace_id;
    if (list.count == (size_t)list.input.limit) {
        char limit[8];
        snprintf(limit, sizeof(limit), "%u", (unsigned)list.input.limit);
        const bare_html_field fields[] = {FIELD("workspace", workspace), FIELD("limit", app_string(limit)),
            FIELD("after", app_string(list.records[list.count - 1].slug))};
        status = web_view(request, "file_next", fields, COUNT(fields), &next);
        if (status != BARE_OK) return web_error(request, status);
    }
    const bare_html_field fields[] = {FIELD("workspace", workspace),
        FIELD("csrf", app_string(list.identity->csrf)), MARKUP("files", rows), MARKUP("next", next)};
    bare_str content;
    status = web_view(request, "files", fields, COUNT(fields), &content);
    return status == BARE_OK ? web_frame(request, 200, BARE_STR("Files"), content, "layout")
                             : web_error(request, status);
}

bare_response *web_file_upload(bare_request *request)
{
    app_state *app = bare_request_app_context(request);
    file_query query;
    bare_status status = file_request(request, app, &query);
    if (status == BARE_OK && !app_csrf(query.identity, bare_request_header(request, "X-CSRF-Token")))
        status = BARE_FORBIDDEN;
    if (status == BARE_OK) status = publish_upload(request, app, &query, NULL);
    return status == BARE_OK ? metadata(request, &query) : bare_error(request, status);
}

static bare_status text_part(const bare_multipart *form, const char *name, char *out,
                             size_t capacity, bare_str *value)
{
    const bare_part *part = bare_multipart_field(form, name);
    size_t size = bare_part_size(part);
    if (!size || size > capacity || bare_part_filename(part).data) return BARE_BAD_INPUT;
    size_t read = 0;
    bare_status status = bare_part_read(part, 0, out, capacity, &read);
    if (status == BARE_OK && read != size) return BARE_IO;
    *value = (bare_str){out, read};
    return status;
}

bare_response *web_file_form(bare_request *request)
{
    app_state *app = bare_request_app_context(request);
    if (!app_files_enabled(app)) return web_error(request, BARE_NOT_FOUND);
    workspace_input input;
    bare_status status = workspace_input_bind(request, &input);
    const bare_multipart *form = NULL;
    if (status == BARE_OK) status = bare_multipart_parse(request, 3, &form);
    const bare_part *upload = bare_multipart_field(form, "upload");
    if (status == BARE_OK && (bare_multipart_count(form) != 3 || !bare_part_filename(upload).len))
        status = BARE_BAD_INPUT;
    char file_id[40], csrf[64];
    bare_str slug, token;
    if (status == BARE_OK) status = text_part(form, "file_id", file_id, sizeof(file_id), &slug);
    if (status == BARE_OK) status = text_part(form, "csrf", csrf, sizeof(csrf), &token);
    if (status != BARE_OK) return web_error(request, status);
    const actor *identity = bare_request_actor(request);
    if (!app_csrf(identity, token)) return web_error(request, BARE_FORBIDDEN);
    if (!app_slug(slug)) return web_error(request, BARE_BAD_INPUT);
    file_query query = {.identity = identity, .workspace = input.workspace_id, .slug = slug, .now = app_now(app)};
    status = publish_upload(request, app, &query, upload);
    if (status != BARE_OK) return web_error(request, status);
    char path[80];
    snprintf(path, sizeof(path), "/workspaces/%.*s/files", (int)query.workspace.len, query.workspace.data);
    return bare_htmx_redirect(request, path);
}

bare_response *web_file_delete(bare_request *request)
{
    app_state *app = bare_request_app_context(request);
    if (!app_files_enabled(app)) return web_error(request, BARE_NOT_FOUND);
    file_delete_input input;
    bare_status status = file_delete_input_bind(request, &input);
    if (status != BARE_OK) return web_error(request, status);
    const actor *identity = bare_request_actor(request);
    if (!app_csrf(identity, input.csrf)) return web_error(request, BARE_FORBIDDEN);
    file_query query = {.identity = identity, .workspace = input.workspace_id, .slug = input.file_id, .now = app_now(app)};
    status = delete_blob(request, app, &query);
    if (status != BARE_OK) return web_error(request, status);
    char path[80];
    snprintf(path, sizeof(path), "/workspaces/%.*s/files", (int)query.workspace.len, query.workspace.data);
    return bare_htmx_redirect(request, path);
}

#endif
