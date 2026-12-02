#include "app.h"
#include "attachments.h"
#define BARE_DECLARE_FEATURE_HANDLERS
#include "features/routes.inc"
#undef BARE_DECLARE_FEATURE_HANDLERS
#ifdef BARE_DEV
#include "dev.h"
#endif

#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#define COUNT(a) (sizeof(a) / sizeof(*(a)))

static bare_response *live(bare_request *request)
{
    health_output health = {.status = BARE_STR("alive")};
    return bare_json(request, &health_output_spec, &health);
}

static bare_status observe_ready(const bare_row *row, void *context)
{
    (void)row;
    *(bool *)context = true;
    return BARE_OK;
}

static bare_status check_ready(bare_tx *tx, void *context)
{
    return bare_tx_query(tx, "SELECT 1 FROM bare_migrations LIMIT 1", NULL, 0, observe_ready, context);
}

static bare_response *ready(bare_request *request)
{
    app_state *app = bare_request_app_context(request);
    bool found = false;
    bare_status status = bare_db_read(app->db, request, check_ready, &found);
    if (status != BARE_OK || !found) return bare_error(request, BARE_BUSY);
    health_output health = {.status = BARE_STR("ready")};
    return bare_json(request, &health_output_spec, &health);
}

static bare_response *metrics(bare_request *request)
{
    bare_metrics m = bare_request_metrics(request);
    const app_state *app = bare_request_app_context(request);
    bare_trace_metrics traces = bare_tracer_metrics(app->tracer);
    char bytes[920];
    int len = snprintf(bytes, sizeof(bytes),
        "bare_requests_admitted_total %llu\nbare_requests_rejected_total %llu\n"
        "bare_requests_completed_total %llu\nbare_requests_cancelled_total %llu\n"
        "bare_connections_rejected_total %llu\nbare_requests_queued %llu\nbare_requests_active %llu\n"
        "bare_streams_active %llu\nbare_websockets_active %llu\nbare_connections_active %llu\n"
        "bare_trace_spans_exported_total %llu\nbare_trace_spans_dropped_total %llu\nbare_trace_spans_failed_total %llu\n",
        (unsigned long long)m.admitted, (unsigned long long)m.rejected,
        (unsigned long long)m.completed, (unsigned long long)m.cancelled,
        (unsigned long long)m.connection_rejects, (unsigned long long)m.queued,
        (unsigned long long)m.active, (unsigned long long)m.streams, (unsigned long long)m.websockets,
        (unsigned long long)m.connections, (unsigned long long)traces.exported,
        (unsigned long long)traces.dropped, (unsigned long long)traces.failed);
    if (len <= 0 || (size_t)len >= sizeof(bytes)) return bare_error(request, BARE_INTERNAL);
    return bare_reply(request, 200, "text/plain; version=0.0.4", (bare_str){bytes, (size_t)len});
}

static bare_response *openapi(bare_request *request)
{
    app_state *state = bare_request_app_context(request);
    bare_app app = app_routes(state);
    size_t length = 0;
    char *document = bare_openapi(&app, "bare issues", &length);
    bare_response *response = document ?
        bare_reply(request, 200, "application/json", (bare_str){document, length}) : NULL;
    free(document);
    return response ? response : bare_error(request, BARE_INTERNAL);
}

#define API(verb, path_text, guard, input_spec, output_spec, many, callback) \
    {.method = (verb), .path = (path_text), .access = (guard), .api = true, .output_many = (many), \
     .input = &(input_spec), .output = &(output_spec), .handler = (callback), .source = BARE_SOURCE}

#define WEB(verb, path_text, guard, input_spec, callback) \
    {.method = (verb), .path = (path_text), .access = (guard), .input = (input_spec), \
     .handler = (callback), .source = BARE_SOURCE}

#define ISSUE_WRITE(verb, path_text, input_spec, output_spec, check_revision, callback) \
    {.method = (verb), .path = (path_text), .access = BARE_API_TOKEN, .api = true, \
     .conditional_write = (check_revision), .idempotent_write = true, \
     .input = &(input_spec), .output = &(output_spec), .handler = (callback), .source = BARE_SOURCE}

static const bare_route routes[] = {
    API(BARE_GET, "/health/live", BARE_PUBLIC, empty_input_spec, health_output_spec, false, live),
    API(BARE_GET, "/health/ready", BARE_PUBLIC, empty_input_spec, health_output_spec, false, ready),
    WEB(BARE_GET, "/openapi.json", BARE_PUBLIC, NULL, openapi),
    WEB(BARE_GET, "/metrics", BARE_API_TOKEN, NULL, metrics),
    API(BARE_GET, "/api/workspaces/{workspace_id}/issues", BARE_API_TOKEN,
        issue_list_input_spec, issue_output_spec, true, issues_api_list),
    ISSUE_WRITE(BARE_POST, "/api/workspaces/{workspace_id}/issues",
        issue_create_json_spec, issue_output_spec, false, issues_api_create),
    API(BARE_GET, "/api/workspaces/{workspace_id}/issues/{issue_id}", BARE_API_TOKEN,
        issue_show_input_spec, issue_output_spec, false, issues_api_show),
    ISSUE_WRITE(BARE_PATCH, "/api/workspaces/{workspace_id}/issues/{issue_id}",
        issue_update_json_spec, issue_output_spec, true, issues_api_update),
    ISSUE_WRITE(BARE_DELETE, "/api/workspaces/{workspace_id}/issues/{issue_id}",
        issue_show_input_spec, health_output_spec, true, issues_api_delete),
    API(BARE_GET, "/api/workspaces/{workspace_id}/files", BARE_API_TOKEN,
        file_list_input_spec, file_output_spec, true, files_list),
    API(BARE_GET, "/api/workspaces/{workspace_id}/files/{file_id}", BARE_API_TOKEN,
        file_input_spec, file_output_spec, false, files_show),
    {.method = BARE_PUT, .path = "/api/workspaces/{workspace_id}/files/{file_id}", .access = BARE_API_TOKEN,
     .api = true, .spool_body = true, .spool_max_bytes = APP_UPLOAD_LIMIT,
     .input = &file_input_spec, .output = &file_output_spec,
     .handler = files_create, .source = BARE_SOURCE},
    API(BARE_DELETE, "/api/workspaces/{workspace_id}/files/{file_id}", BARE_API_TOKEN,
        file_input_spec, health_output_spec, false, files_delete),
    {.method = BARE_GET, .path = "/api/workspaces/{workspace_id}/files/{file_id}/download", .access = BARE_API_TOKEN,
     .api = true, .binary_output = true, .input = &file_input_spec, .handler = files_download, .source = BARE_SOURCE},
    {.method = BARE_GET, .path = "/api/workspaces/{workspace_id}/files/{file_id}/preview", .access = BARE_API_TOKEN,
     .api = true, .binary_output = true, .binary_media_type = "image/png", .input = &file_input_spec,
     .handler = files_preview, .source = BARE_SOURCE},
#include "features/routes.inc"
#ifndef BARE_API_ONLY
    WEB(BARE_GET, "/", BARE_SESSION, NULL, web_home),
    WEB(BARE_GET, "/sign-in", BARE_PUBLIC, NULL, web_sign_in),
    WEB(BARE_GET, "/admin", BARE_SESSION, NULL, web_admin),
    WEB(BARE_GET, "/admin/activity", BARE_SESSION, NULL, web_admin_activity),
    WEB(BARE_GET, "/admin/jobs", BARE_SESSION, NULL, web_admin_jobs),
    WEB(BARE_GET, "/admin/schedules", BARE_SESSION, NULL, web_admin_schedules),
    WEB(BARE_GET, "/admin/audit", BARE_SESSION, &admin_audit_input_spec, web_admin_audit),
    WEB(BARE_GET, "/admin/rollouts", BARE_SESSION, &admin_rollout_input_spec, web_admin_rollout),
    WEB(BARE_POST, "/admin/jobs/{job_id}/retry", BARE_SESSION, &job_retry_input_spec, web_admin_retry),
    WEB(BARE_GET, "/auth/confirm", BARE_PUBLIC, NULL, web_confirm),
    WEB(BARE_POST, "/auth/login", BARE_PUBLIC, &sign_in_input_spec, web_login),
    WEB(BARE_POST, "/sign-out", BARE_SESSION, &csrf_input_spec, web_logout),
    WEB(BARE_GET, "/account", BARE_SESSION, NULL, web_account),
    WEB(BARE_GET, "/auth/link/confirm", BARE_SESSION, NULL, web_link_confirm),
    WEB(BARE_POST, "/auth/link", BARE_SESSION, &account_link_input_spec, web_link),
    WEB(BARE_GET, "/workspaces/{workspace_id}/issues", BARE_WORKSPACE_MEMBER, &issue_list_input_spec, web_list),
    WEB(BARE_POST, "/workspaces/{workspace_id}/issues", BARE_WORKSPACE_MEMBER, &issue_create_input_spec, web_create),
    WEB(BARE_GET, "/workspaces/{workspace_id}/issues/{issue_id}", BARE_WORKSPACE_MEMBER, &issue_show_input_spec, web_show),
    WEB(BARE_POST, "/workspaces/{workspace_id}/issues/{issue_id}", BARE_WORKSPACE_MEMBER, &issue_update_input_spec, web_edit),
    WEB(BARE_GET, "/workspaces/{workspace_id}/settings", BARE_WORKSPACE_MEMBER, &workspace_input_spec, web_workspace),
    WEB(BARE_POST, "/workspaces/{workspace_id}/invitations", BARE_WORKSPACE_MEMBER, &invite_input_spec, web_invite),
    WEB(BARE_POST, "/workspaces/{workspace_id}/members/{user_id}/remove", BARE_WORKSPACE_MEMBER, &member_input_spec, web_remove),
    WEB(BARE_POST, "/workspaces/{workspace_id}/members/{user_id}/transfer", BARE_WORKSPACE_MEMBER, &member_input_spec, web_transfer),
    WEB(BARE_GET, "/workspaces/{workspace_id}/files", BARE_WORKSPACE_MEMBER, &file_list_input_spec, web_files),
    {.method = BARE_POST, .path = "/workspaces/{workspace_id}/files", .access = BARE_WORKSPACE_MEMBER,
     .spool_body = true, .input = &workspace_input_spec, .handler = web_file_form, .source = BARE_SOURCE},
    {.method = BARE_PUT, .path = "/workspaces/{workspace_id}/files/{file_id}", .access = BARE_WORKSPACE_MEMBER,
     .spool_body = true, .spool_max_bytes = APP_UPLOAD_LIMIT,
     .input = &file_input_spec, .handler = web_file_upload, .source = BARE_SOURCE},
    WEB(BARE_GET, "/workspaces/{workspace_id}/files/{file_id}/download", BARE_WORKSPACE_MEMBER, &file_input_spec, files_download),
    WEB(BARE_GET, "/workspaces/{workspace_id}/files/{file_id}/preview", BARE_WORKSPACE_MEMBER, &file_input_spec, files_preview),
    WEB(BARE_POST, "/workspaces/{workspace_id}/files/{file_id}/delete", BARE_WORKSPACE_MEMBER, &file_delete_input_spec, web_file_delete),
    WEB(BARE_GET, "/assets/app.css", BARE_PUBLIC, NULL, web_css),
    WEB(BARE_GET, "/assets/htmx.js", BARE_PUBLIC, NULL, web_htmx),
#ifdef BARE_DEV
    WEB(BARE_GET, "/__bare/reload.js", BARE_PUBLIC, NULL, app_dev_script),
    WEB(BARE_GET, "/__bare/events", BARE_PUBLIC, NULL, app_dev_events),
#endif
#endif
};

bare_app app_routes(app_state *state)
{
    return (bare_app){.routes = routes, .route_count = COUNT(routes), .context = state,
        .authorize = app_authorize, .authorized = state->actor_limit,
#ifdef BARE_DEV
        .before = app_dev_prepare,
#endif
#ifndef BARE_API_ONLY
        .on_error = web_error,
#endif
    };
}
