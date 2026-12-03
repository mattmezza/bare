#include "app.h"
#include "contracts.gen.h"

#include <openssl/crypto.h>
#include <string.h>

static bare_status authorize(bare_request *request, bare_access access)
{
    const app_state *state = bare_request_app_context(request);
    const bare_str header = bare_request_header(request, "Authorization");
    if (access != BARE_API_TOKEN || !state->api_key || strlen(state->api_key) != 64 || header.len != 71 ||
        memcmp(header.data, "Bearer ", 7) || CRYPTO_memcmp(header.data + 7, state->api_key, 64))
        return BARE_UNAUTHENTICATED;
    return BARE_OK;
}

typedef struct {
    bare_str id;
    char title[80];
    size_t length;
    bool found;
} note_read;

static bare_status read_title(const bare_row *row, void *context)
{
    note_read *note = context;
    bare_str title = bare_row_get(row, 0).bytes;
    if (!title.data || title.len > sizeof(note->title)) return BARE_INTERNAL;
    memcpy(note->title, title.data, title.len);
    note->length = title.len;
    note->found = true;
    return BARE_OK;
}

static bare_status find_note(bare_tx *tx, void *context)
{
    note_read *note = context;
    const bare_value id = bare_text(note->id);
    bare_status status = bare_tx_query(tx, "SELECT title FROM notes WHERE id = ?", &id, 1, read_title, note);
    return status == BARE_OK && !note->found ? BARE_NOT_FOUND : status;
}

static bare_response *show_note(bare_request *request)
{
    note_lookup input;
    bare_status status = note_lookup_bind(request, &input);
    if (status != BARE_OK) return bare_error(request, status);

    const app_state *state = bare_request_app_context(request);
    note_read note = {.id = input.id};
    status = bare_db_read(state->db, request, find_note, &note);
    if (status != BARE_OK) return bare_error(request, status);
    const note_view view = {.id = input.id, .title = {note.title, note.length}};
    return bare_json(request, &note_view_spec, &view);
}

static bare_status save_note(bare_tx *tx, void *context)
{
    const note_write *input = context;
    const bare_value args[] = {bare_text(input->id), bare_text(input->title)};
    return bare_tx_exec(tx, "INSERT INTO notes(id, title) VALUES(?, ?)"
                            " ON CONFLICT(id) DO UPDATE SET title = excluded.title",
                        args, 2, NULL);
}

static bare_response *put_note(bare_request *request)
{
    note_write input;
    bare_validation errors;
    bare_status status = note_write_bind_checked(request, &input, &errors);
    if (status == BARE_BAD_INPUT) return bare_validation_error(request, &errors);
    if (status != BARE_OK) return bare_error(request, status);

    const app_state *state = bare_request_app_context(request);
    status = bare_db_write(state->db, request, save_note, &input);
    if (status != BARE_OK) return bare_error(request, status);
    const note_view view = {.id = input.id, .title = input.title};
    return bare_json(request, &note_view_spec, &view);
}

static const bare_route routes[] = {
    {.method = BARE_GET, .path = "/health/ready", .access = BARE_PUBLIC, .api = true,
     .input = &empty_input_spec, .output = &health_output_spec, .handler = app_ready, .source = BARE_SOURCE},
    {.method = BARE_GET, .path = "/openapi.json", .access = BARE_PUBLIC, .handler = app_openapi, .source = BARE_SOURCE},
    {.method = BARE_GET, .path = "/api/notes/{id}", .access = BARE_API_TOKEN, .api = true,
     .input = &note_lookup_spec, .output = &note_view_spec, .handler = show_note, .source = BARE_SOURCE},
    {.method = BARE_PUT, .path = "/api/notes/{id}", .access = BARE_API_TOKEN, .api = true,
     .input = &note_write_spec, .output = &note_view_spec, .handler = put_note, .source = BARE_SOURCE},
};

bare_app app_routes(app_state *state)
{
    return (bare_app){.routes = routes, .route_count = sizeof(routes) / sizeof(*routes),
        .context = state, .public_origin = state->origin, .authorize = authorize};
}
