#ifndef APP_H
#define APP_H
#include "bare_db.h"

typedef struct {
    bare_db *db;
    const char *origin;
#ifdef APP_API_AUTH
    const char *api_key;
#endif
#ifdef BARE_DEV
    const char *dev_directory, *dev_secret;
#endif
} app_state;

bare_app app_routes(app_state *state);
bare_response *app_ready(bare_request *request);
bare_response *app_openapi(bare_request *request);

#endif
