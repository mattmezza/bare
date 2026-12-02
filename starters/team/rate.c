#include "rate.h"

#include <inttypes.h>
#include <stdio.h>

static bare_str rate_key(bare_request *request, void *context)
{
    const actor *identity = bare_request_actor(request);
    if (!identity) return (bare_str){0};
    const app_rate_scope *scope = context;
    if (*scope == APP_RATE_CREDENTIAL && identity->api) return app_string(identity->digest);
    if (*scope == APP_RATE_WORKSPACE) {
        /* The guard established browser membership. The API token's scope
         * comes from SQLite. A caller-controlled path cannot select its key. */
        bare_str workspace = identity->api ? app_string(identity->workspace) :
            bare_request_route(request)->access == BARE_WORKSPACE_MEMBER ?
            bare_request_param(request, "workspace_id") : (bare_str){0};
        if (workspace.len) return workspace;
    }
    char *key = bare_request_alloc(request, 32);
    if (!key) return (bare_str){0};
    int size = snprintf(key, 32, "account/%" PRId64, identity->user_id);
    return (bare_str){key, (size_t)size};
}

static bare_response *limit_actor(bare_request *request, void *context)
{
    if (!bare_request_actor(request)) return NULL; /* Separate metrics credential. */
    bare_layer layer = bare_rate_limit(context);
    return layer.before(request, layer.context);
}

bare_status app_rate_open(app_state *app, unsigned requests, unsigned seconds, app_rate_scope scope,
                          bool shared, bare_rate_limiter **out)
{
    static const app_rate_scope scopes[] = {APP_RATE_ACCOUNT, APP_RATE_CREDENTIAL, APP_RATE_WORKSPACE};
    static const char *const buckets[] = {"team-account", "team-credential", "team-workspace"};
    if (!out) return BARE_INVALID;
    *out = NULL;
    if ((unsigned)scope >= sizeof(scopes) / sizeof(*scopes) || seconds > 3600) return BARE_INVALID;
    app->actor_limit = (bare_layer){0};
    app->actor_limiter = NULL;
    if (!requests) return BARE_OK;
    bare_status status = bare_rate_open(&(bare_rate_options){.requests = requests, .window_ms = seconds * 1000,
        .capacity = 2048, .key = rate_key, .context = (void *)&scopes[scope],
        .shared = shared ? app->db : NULL, .bucket = buckets[scope]}, out);
    if (status == BARE_OK) {
        app->actor_limiter = *out;
        app->actor_limit = (bare_layer){.before = limit_actor, .context = *out};
    }
    return status;
}
