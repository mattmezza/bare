#include "app.h"
#include "embedded.h"

#include <assert.h>
#include <string.h>

#ifdef APP_HTML
static bool contains(bare_str body, const char *needle)
{
    return memmem(body.data, body.len, needle, strlen(needle)) != NULL;
}
#endif

int main(void)
{
    app_state state = {0};
    assert(bare_db_open(&(bare_db_options){.path = ":memory:"}, &state.db) == BARE_OK);
    assert(bare_db_migrate(state.db, app_migrations, app_migration_count, BARE_MIGRATE_APPLY, NULL, NULL) == BARE_OK);
    const bare_app app = app_routes(&state);
    bare_test_response response;
    bare_test_input input = {.method = BARE_GET, .target = "/health/ready"};
    assert(bare_test_request(&app, &input, &response) == BARE_OK && response.code == 200);
    bare_test_response_destroy(&response);
#ifdef APP_HTML
    input.target = "/";
    assert(bare_test_request(&app, &input, &response) == BARE_OK && response.code == 200);
    assert(contains(response.body, "<!doctype html>") && contains(response.body, "This text came from SQLite."));
    bare_test_response_destroy(&response);
    const bare_header headers[] = {{"HX-Request", "true"}, {"HX-Request-Type", "partial"}};
    input.target = "/welcome";
    input.headers = headers;
    input.header_count = sizeof(headers) / sizeof(*headers);
    assert(bare_test_request(&app, &input, &response) == BARE_OK && response.code == 200);
    assert(!contains(response.body, "<!doctype html>") && contains(response.body, "This text came from SQLite."));
    assert(bare_test_header(&response, "Vary").len);
    bare_test_response_destroy(&response);
#endif
    assert(bare_db_close(state.db) == BARE_OK);
}
