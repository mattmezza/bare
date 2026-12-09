#include "app.h"
#include "contracts.gen.h"

#ifdef APP_HTML
#include "embedded.h"
#include <string.h>
#ifdef BARE_DEV
#include "dev.h"

app_dev_settings app_dev_config(const bare_request *request)
{
    const app_state *state = bare_request_app_context(request);
    return (app_dev_settings){.directory = state->dev_directory, .secret = state->dev_secret};
}
#endif

typedef struct {
    char bytes[160];
    size_t length;
} welcome_text;

static bare_status read_message(const bare_row *row, void *context)
{
    welcome_text *text = context;
    bare_str message = bare_row_get(row, 0).bytes;
    if (!message.data || message.len > sizeof(text->bytes)) return BARE_INTERNAL;
    memcpy(text->bytes, message.data, message.len);
    text->length = message.len;
    return BARE_OK;
}

static bare_status load_welcome(bare_tx *tx, void *context)
{
    const bare_value slug = bare_text(BARE_STR("welcome"));
    return bare_tx_query(tx, "SELECT message FROM site_content WHERE slug = ?", &slug, 1, read_message, context);
}

static bare_response *welcome(bare_request *request)
{
    const app_state *state = bare_request_app_context(request);
    welcome_text text = {0};
    bare_status status = bare_db_read(state->db, request, load_welcome, &text);
    if (status != BARE_OK) return bare_error(request, status);
    if (!text.length) return bare_error(request, BARE_NOT_FOUND);

    const bare_templates *templates = &app_templates;
    bare_str reload = {0};
#ifdef BARE_DEV
    templates = app_dev_templates(request);
    reload = app_dev_injection(request);
#endif
    const bare_html_field fields[] = {
        {.name = "message", .value = {text.bytes, text.length}},
        {.name = "reload", .value = reload, .trusted_html = true},
    };
    bool fragment = bare_htmx_fragment(request);
    const char *view = fragment ? "welcome" : "home";
    bare_response *response = bare_html(request, 200, templates, view, fields, fragment ? 1 : 2);
    if (bare_htmx_vary(response) != BARE_OK ||
        bare_response_header(response, "Content-Security-Policy",
            "default-src 'self'; object-src 'none'; base-uri 'none'; frame-ancestors 'none'") != BARE_OK)
        return bare_error(request, BARE_INTERNAL);
#ifdef BARE_DEV
    if (!fragment && app_dev_cookie(request, response) != BARE_OK) return bare_error(request, BARE_INTERNAL);
#endif
    return response;
}

static bare_response *css(bare_request *request)
{
#ifdef BARE_DEV
    bare_str content = app_dev_css(request);
    return bare_reply(request, 200, "text/css; charset=utf-8", content);
#else
    return bare_asset_reply(request, &app_css_asset, false);
#endif
}

static bare_response *htmx(bare_request *request) { return bare_asset_reply(request, &app_htmx_asset, false); }
static bare_response *alpine(bare_request *request) { return bare_asset_reply(request, &app_alpine_asset, false); }
#endif

static const bare_route routes[] = {
    {.method = BARE_GET, .path = "/health/ready", .access = BARE_PUBLIC, .api = true,
     .input = &empty_input_spec, .output = &health_output_spec, .handler = app_ready, .source = BARE_SOURCE},
    {.method = BARE_GET, .path = "/openapi.json", .access = BARE_PUBLIC, .handler = app_openapi, .source = BARE_SOURCE},
#ifdef APP_HTML
    {.method = BARE_GET, .path = "/", .access = BARE_PUBLIC, .handler = welcome, .source = BARE_SOURCE},
    {.method = BARE_GET, .path = "/welcome", .access = BARE_PUBLIC, .handler = welcome, .source = BARE_SOURCE},
    {.method = BARE_GET, .path = "/assets/app.css", .access = BARE_PUBLIC, .handler = css, .source = BARE_SOURCE},
    {.method = BARE_GET, .path = "/assets/htmx.js", .access = BARE_PUBLIC, .handler = htmx, .source = BARE_SOURCE},
    {.method = BARE_GET, .path = "/assets/alpine.js", .access = BARE_PUBLIC, .handler = alpine, .source = BARE_SOURCE},
#ifdef BARE_DEV
    {.method = BARE_GET, .path = "/__bare/reload.js", .access = BARE_PUBLIC, .handler = app_dev_script, .source = BARE_SOURCE},
    {.method = BARE_GET, .path = "/__bare/events", .access = BARE_PUBLIC, .handler = app_dev_events, .source = BARE_SOURCE},
#endif
#endif
};

bare_app app_routes(app_state *state)
{
    return (bare_app){.routes = routes, .route_count = sizeof(routes) / sizeof(*routes),
        .context = state, .public_origin = state->origin,
#ifdef BARE_DEV
        .before = app_dev_prepare,
#endif
    };
}
