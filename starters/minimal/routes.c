#include "app.h"
#include "contracts.gen.h"

static bare_response *home(bare_request *request)
{
    return bare_reply(request, 200, "text/plain; charset=utf-8", BARE_STR("Hello from bare\n"));
}

static const bare_route routes[] = {
    {.method = BARE_GET, .path = "/", .access = BARE_PUBLIC, .handler = home, .source = BARE_SOURCE},
    {.method = BARE_GET, .path = "/health/ready", .access = BARE_PUBLIC, .api = true,
     .input = &empty_input_spec, .output = &health_output_spec, .handler = app_ready, .source = BARE_SOURCE},
    {.method = BARE_GET, .path = "/openapi.json", .access = BARE_PUBLIC, .handler = app_openapi, .source = BARE_SOURCE},
};

bare_app app_routes(app_state *state)
{
    return (bare_app){.routes = routes, .route_count = sizeof(routes) / sizeof(*routes),
        .context = state, .public_origin = state->origin};
}
