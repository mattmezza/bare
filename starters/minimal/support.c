#include "app.h"
#include "contracts.gen.h"

#include <stdlib.h>

#ifdef APP_DATABASE
static bare_status ping_row(const bare_row *row, void *unused)
{
    (void)unused;
    return bare_row_get(row, 0).i64 == 1 ? BARE_OK : BARE_INTERNAL;
}

static bare_status ping(bare_tx *tx, void *unused)
{
    (void)unused;
    return bare_tx_query(tx, "SELECT 1", NULL, 0, ping_row, NULL);
}
#endif

bare_response *app_ready(bare_request *request)
{
#ifdef APP_DATABASE
    const app_state *state = bare_request_app_context(request);
    bare_status status = bare_db_read(state->db, request, ping, NULL);
    if (status != BARE_OK) return bare_error(request, BARE_BUSY);
#endif
    const health_output health = {.status = BARE_STR("ready")};
    return bare_json(request, &health_output_spec, &health);
}

bare_response *app_openapi(bare_request *request)
{
    const bare_app app = app_routes(bare_request_app_context(request));
    size_t length = 0;
    char *json = bare_openapi(&app, APP_STARTER, &length);
    if (!json) return bare_error(request, BARE_INTERNAL);
    bare_response *response = bare_reply(request, 200, "application/json", (bare_str){json, length});
    free(json);
    return response;
}
