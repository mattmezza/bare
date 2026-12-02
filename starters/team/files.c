#include "app.h"
#include "bare_files.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

typedef struct {
    char slug[41], key[65];
    int64_t author, bytes;
} file_record;

typedef struct {
    const actor *identity;
    bare_str workspace, slug;
    file_record record;
} file_query;

static bare_status record_row(const bare_row *row, void *context)
{
    file_record *record = context;
    bare_status status = app_copy_column(row, 0, record->key, sizeof(record->key));
    record->author = bare_row_get(row, 1).i64;
    record->bytes = bare_row_get(row, 2).i64;
    return status;
}

static bare_status find_record(bare_tx *tx, file_query *query)
{
    const bare_value values[] = {bare_text(query->workspace), bare_text(query->slug)};
    bare_status status = bare_tx_query(tx, "SELECT storage_key,author_id,bytes FROM workspace_files"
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
    if (status != BARE_OK) return status;
    const bare_value values[] = {bare_text(query->workspace), bare_text(query->slug),
        bare_text(app_string(query->record.key)), bare_i64(query->identity->user_id), bare_i64(query->record.bytes)};
    return bare_tx_exec(tx, "INSERT INTO workspace_files(workspace,slug,storage_key,author_id,bytes)"
                        " VALUES(?1,?2,?3,?4,?5)", values, 5, NULL);
}

static bare_status check_create(bare_tx *tx, void *context)
{
    file_query *query = context;
    workspace_role role;
    bare_status status = app_membership(tx, query->identity, query->workspace, &role);
    if (status != BARE_OK) return status;
    status = find_record(tx, query);
    if (status == BARE_OK) return BARE_CONFLICT;
    return status == BARE_NOT_FOUND ? BARE_OK : status;
}

static bare_status remove_record(bare_tx *tx, void *context)
{
    file_query *query = context;
    workspace_role role;
    bare_status status = app_membership(tx, query->identity, query->workspace, &role);
    if (status == BARE_OK) status = find_record(tx, query);
    if (status != BARE_OK) return status;
    if (role < ROLE_ADMIN && query->identity->user_id != query->record.author) return BARE_NOT_FOUND;
    const bare_value values[] = {bare_text(query->workspace), bare_text(query->slug)};
    return bare_tx_exec(tx, "DELETE FROM workspace_files WHERE workspace=?1 AND slug=?2", values, 2, NULL);
}

static bare_status file_request(bare_request *request, const app_state *app, file_query *query)
{
    if (!app->files) return BARE_NOT_FOUND;
    file_input input;
    bare_status status = file_input_bind(request, &input);
    if (status != BARE_OK || !app_slug(input.file_id)) return BARE_BAD_INPUT;
    *query = (file_query){.identity = bare_request_actor(request), .workspace = input.workspace_id, .slug = input.file_id};
    return BARE_OK;
}

static bare_response *metadata(bare_request *request, const file_query *query)
{
    file_output result = {.workspace_id = query->workspace, .file_id = query->slug, .bytes = query->record.bytes};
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

bare_response *files_create(bare_request *request)
{
    app_state *app = bare_request_app_context(request);
    file_query query;
    bare_status status = file_request(request, app, &query);
    bare_str media = bare_request_header(request, "Content-Type");
    if (status == BARE_OK && (media.len != 24 || strncasecmp(media.data, "application/octet-stream", 24)))
        status = BARE_BAD_INPUT;
    if (status == BARE_OK) status = bare_db_read(app->db, request, check_create, &query);
    if (status == BARE_OK) status = app_secret(query.record.key);
    if (status != BARE_OK) return bare_error(request, status);
    query.record.bytes = (int64_t)bare_upload_size(request);
    bare_str key = app_string(query.record.key);
    bare_blob_driver storage = bare_local_blobs_interface(app->files);
    status = bare_upload_to_blob(request, &storage, key);
    if (status == BARE_OK) status = bare_db_write(app->db, request, create_record, &query);
    if (status != BARE_OK) {
        remove_blob(app, key);
        return bare_error(request, status);
    }
    return metadata(request, &query);
}

bare_response *files_download(bare_request *request)
{
    app_state *app = bare_request_app_context(request);
    file_query query;
    bare_status status = file_request(request, app, &query);
    if (status == BARE_OK) status = bare_db_read(app->db, request, load_record, &query);
    int fd;
    if (status == BARE_OK) status = bare_local_blob_open(app->files, app_string(query.record.key), &fd);
    if (status != BARE_OK) return bare_error(request, status);
    char name[45], etag[67];
    snprintf(name, sizeof(name), "%.*s.bin", (int)query.slug.len, query.slug.data);
    snprintf(etag, sizeof(etag), "\"%s\"", query.record.key);
    return bare_file_reply(request, fd, &(bare_file_options){.attachment = name, .etag = etag});
}

bare_response *files_delete(bare_request *request)
{
    app_state *app = bare_request_app_context(request);
    file_query query;
    bare_status status = file_request(request, app, &query);
    if (status == BARE_OK) status = bare_db_write(app->db, request, remove_record, &query);
    if (status != BARE_OK) return bare_error(request, status);
    remove_blob(app, app_string(query.record.key));
    health_output output = {.status = BARE_STR("deleted")};
    return bare_json(request, &health_output_spec, &output);
}

typedef struct {
    const actor *identity;
    file_list_input input;
    file_record records[50];
    size_t count;
} listing;

static bare_status list_row(const bare_row *row, void *context)
{
    listing *list = context;
    if (list->count >= sizeof(list->records) / sizeof(*list->records)) return BARE_INTERNAL;
    file_record *record = &list->records[list->count++];
    record->bytes = bare_row_get(row, 1).i64;
    return app_copy_column(row, 0, record->slug, sizeof(record->slug));
}

static bare_status load_list(bare_tx *tx, void *context)
{
    listing *list = context;
    workspace_role role;
    bare_status status = app_membership(tx, list->identity, list->input.workspace_id, &role);
    if (status != BARE_OK) return status;
    const bare_value values[] = {bare_text(list->input.workspace_id),
        bare_text(list->input.has_after ? list->input.after : BARE_STR("")), bare_i64(list->input.limit)};
    return bare_tx_query(tx, "SELECT slug,bytes FROM workspace_files WHERE workspace=?1 AND slug>?2"
                         " ORDER BY slug LIMIT ?3", values, 3, list_row, list);
}

bare_response *files_list(bare_request *request)
{
    app_state *app = bare_request_app_context(request);
    if (!app->files) return bare_error(request, BARE_NOT_FOUND);
    listing list = {.identity = bare_request_actor(request)};
    bare_status status = file_list_input_bind(request, &list.input);
    if (status != BARE_OK || (list.input.has_after && !app_slug(list.input.after)))
        return bare_error(request, BARE_BAD_INPUT);
    if (!list.input.has_limit) list.input.limit = 25;
    if (list.input.limit <= 0 || list.input.limit > 50) return bare_error(request, BARE_BAD_INPUT);
    status = bare_db_read(app->db, request, load_list, &list);
    if (status != BARE_OK) return bare_error(request, status);
    file_output output[50];
    for (size_t i = 0; i < list.count; ++i) {
        output[i] = (file_output){.workspace_id = list.input.workspace_id,
            .file_id = app_string(list.records[i].slug), .bytes = list.records[i].bytes};
    }
    return bare_json_list(request, &file_output_spec, output, list.count);
}
