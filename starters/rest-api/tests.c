#include "app.h"
#include "embedded.h"

#include <assert.h>
#include <string.h>

#define TEST_KEY "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"

static void expect(const bare_app *app, const bare_test_input *input, int code, const char *contains)
{
    bare_test_response reply;
    assert(bare_test_request(app, input, &reply) == BARE_OK);
    assert(reply.code == code);
    if (contains) assert(memmem(reply.body.data, reply.body.len, contains, strlen(contains)));
    bare_test_response_destroy(&reply);
}

int main(void)
{
    app_state state = {.api_key = TEST_KEY};
    assert(bare_db_open(&(bare_db_options){.path = ":memory:"}, &state.db) == BARE_OK);
    assert(bare_db_migrate(state.db, app_migrations, app_migration_count, BARE_MIGRATE_APPLY, NULL, NULL) == BARE_OK);
    const bare_app app = app_routes(&state);
    bare_test_input input = {.method = BARE_GET, .target = "/api/notes/first"};
    expect(&app, &input, 401, NULL);
    const bare_header headers[] = {{"Authorization", "Bearer " TEST_KEY}, {"Content-Type", "application/json"}};
    input.headers = headers;
    input.header_count = sizeof(headers) / sizeof(*headers);
    expect(&app, &input, 404, NULL);
    input.method = BARE_PUT;
    input.body = BARE_STR("{\"title\":\"   \"}");
    expect(&app, &input, 422, "\"code\":\"blank\"");
    input.body = BARE_STR("{\"title\":\"First note\"}");
    expect(&app, &input, 200, "\"title\":\"First note\"");
    input.body = BARE_STR("{\"title\":\"Updated note\"}");
    expect(&app, &input, 200, "\"title\":\"Updated note\"");
    input.method = BARE_GET;
    input.body = (bare_str){0};
    expect(&app, &input, 200, "\"title\":\"Updated note\"");
    expect(&app, &(bare_test_input){.method = BARE_GET, .target = "/openapi.json"}, 200, "/api/notes/{id}");
    assert(bare_db_close(state.db) == BARE_OK);
}
