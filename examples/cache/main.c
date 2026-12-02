#include "bare_cache.h"

#include <stdio.h>
#include <string.h>

typedef struct {
    bare_cache *cache;
    bare_str catalog; /* Stand-in for a public read from the catalog service. */
    unsigned loads;
} catalog_app;

static const char catalog_key[] = "catalog:public:v1";

static bare_status load_catalog(void *context, bare_cache_buffer *out)
{
    catalog_app *app = context;
    ++app->loads;
    out->len = app->catalog.len;
    if (out->capacity < out->len) return BARE_TOO_LARGE;
    memcpy(out->data, app->catalog.data, out->len);
    return BARE_OK;
}

static bare_response *catalog_show(bare_request *request)
{
    catalog_app *app = bare_request_app_context(request);
    char body[256];
    bare_cache_buffer result = {.data = body, .capacity = sizeof(body)};
    bare_status status = bare_cache_remember(app->cache, BARE_STR(catalog_key), 30,
                                             load_catalog, app, &result);
    if (status != BARE_OK) return bare_error(request, status);
    return bare_reply(request, 200, "text/plain; charset=utf-8", (bare_str){body, result.len});
}

static bool check_catalog(const bare_app *app, bare_str expected, unsigned expected_loads)
{
    const bare_test_input input = {.method = BARE_GET, .target = "/catalog"};
    bare_test_response response = {0};
    bare_status status = bare_test_request(app, &input, &response);
    const catalog_app *state = app->context;
    bool matches = status == BARE_OK && response.code == 200 && response.body.len == expected.len &&
        !memcmp(response.body.data, expected.data, expected.len) && state->loads == expected_loads;
    if (matches) printf("%.*s (source calls: %u)\n", (int)response.body.len, response.body.data,
                        state->loads);
    bare_test_response_destroy(&response);
    return matches;
}

int main(void)
{
    catalog_app state = {.catalog = BARE_STR("Espresso, tea")};
    if (bare_cache_open(NULL, &state.cache) != BARE_OK) return 1;
    const bare_route route = {
        .method = BARE_GET, .path = "/catalog", .access = BARE_PUBLIC, .handler = catalog_show,
    };
    const bare_app app = {.routes = &route, .route_count = 1, .context = &state};
    bool ok = check_catalog(&app, state.catalog, 1) && check_catalog(&app, state.catalog, 1);

    /* Publish the change at the source before invalidating its cached copy. */
    state.catalog = BARE_STR("Espresso, tea, lemonade");
    ok = ok && bare_cache_forget(state.cache, BARE_STR(catalog_key)) == BARE_OK &&
        check_catalog(&app, state.catalog, 2);
    bare_cache_close(state.cache);
    return ok ? 0 : 1;
}
