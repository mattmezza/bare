#include "app.h"
#include "audit.h"
#include "bare_debug.h"
#include "schedules.h"
#include "workspace_controls.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#define FIELD(key, text) {.name = (key), .value = (text)}
#define MARKUP(key, text) {.name = (key), .value = (text), .trusted_html = true}
#define COUNT(array) (sizeof(array) / sizeof(*(array)))

typedef struct {
    bare_request *request;
    char *data;
    size_t length, capacity;
} rows;

static bare_status append_row(rows *output, const char *view, const bare_html_field *fields, size_t count)
{
    bare_str row;
    bare_status status = web_view(output->request, view, fields, count, &row);
    if (status != BARE_OK) return status;
    if (row.len > output->capacity - output->length) return BARE_TOO_LARGE;
    memcpy(output->data + output->length, row.data, row.len);
    output->length += row.len;
    return BARE_OK;
}

static bare_str number(char out[24], uint64_t value)
{
    int len = snprintf(out, 24, "%llu", (unsigned long long)value);
    return (bare_str){out, len > 0 ? (size_t)len : 0};
}

static bare_status found(const bare_row *row, void *context)
{
    (void)row;
    *(bool *)context = true;
    return BARE_OK;
}

static bare_status operator_allowed(bare_tx *tx, int64_t user)
{
    bool yes = false;
    const bare_value value[] = {bare_i64(user)};
    bare_status status = bare_tx_query(tx, "SELECT 1 FROM bare_operators WHERE user_id=?1",
                                      value, 1, found, &yes);
    if (status != BARE_OK) return status;
    return yes ? BARE_OK : BARE_NOT_FOUND;
}

typedef struct { int64_t user, now; bool grant; } operator_change;

static bare_status change_operator(bare_tx *tx, void *context)
{
    const operator_change *change = context;
    const bare_value values[] = {bare_i64(change->user)};
    if (change->grant) {
        bool exists = false;
        bare_status status = bare_tx_query(tx, "SELECT 1 FROM users WHERE id=?1", values, 1, found, &exists);
        if (status != BARE_OK || !exists) return status == BARE_OK ? BARE_NOT_FOUND : status;
    }
    const char *sql = change->grant ? "INSERT INTO bare_operators(user_id) VALUES(?1) ON CONFLICT DO NOTHING"
                                    : "DELETE FROM bare_operators WHERE user_id=?1";
    int64_t changed;
    bare_status status = bare_tx_exec(tx, sql, values, 1, &changed);
    if (status != BARE_OK || !changed) return status;
    return app_audit_id(tx, change->now, 0, (bare_str){0},
                         change->grant ? AUDIT_OPERATOR_GRANTED : AUDIT_OPERATOR_REVOKED, change->user);
}

bare_status app_admin_operator(app_state *app, int64_t user, bool grant)
{
    if (user <= 0) return BARE_INVALID;
    operator_change change = {.user = user, .now = app_now(app), .grant = grant};
    return bare_db_write(app->db, NULL, change_operator, &change);
}

typedef struct {
    int64_t operator_id;
    uint64_t workspaces, users, pending, failed;
    rows jobs;
} dashboard;

static bare_status summary(const bare_row *row, void *context)
{
    dashboard *view = context;
    view->workspaces = (uint64_t)bare_row_get(row, 0).i64;
    view->users = (uint64_t)bare_row_get(row, 1).i64;
    view->pending = (uint64_t)bare_row_get(row, 2).i64;
    view->failed = (uint64_t)bare_row_get(row, 3).i64;
    return BARE_OK;
}

static bare_status load_summary(bare_tx *tx, void *context)
{
    dashboard *view = context;
    bare_status status = operator_allowed(tx, view->operator_id);
    if (status != BARE_OK) return status;
    return bare_tx_query(tx,
        "SELECT (SELECT count(*) FROM workspaces), (SELECT count(*) FROM users),"
        " (SELECT count(*) FROM bare_jobs WHERE state IN ('pending','running')),"
        " (SELECT count(*) FROM bare_jobs WHERE state='failed')", NULL, 0, summary, view);
}

static bare_status job_row(const bare_row *row, void *context)
{
    rows *jobs = context;
    char id[24], attempts[24];
    bare_str state = bare_row_get(row, 2).bytes;
    int64_t count = bare_row_get(row, 3).i64;
    bare_str retry = {0};
    bare_str job_id = number(id, (uint64_t)bare_row_get(row, 0).i64);
    if (app_equals(state, "failed") && count < 30) {
        const actor *identity = bare_request_actor(jobs->request);
        const bare_html_field form[] = {FIELD("id", job_id), FIELD("csrf", app_string(identity->csrf))};
        bare_status status = web_view(jobs->request, "admin_job_retry", form, COUNT(form), &retry);
        if (status != BARE_OK) return status;
    }
    const bare_html_field fields[] = {
        FIELD("id", job_id), FIELD("kind", bare_row_get(row, 1).bytes), FIELD("state", state),
        FIELD("attempts", number(attempts, (uint64_t)count)), MARKUP("retry", retry),
    };
    return append_row(jobs, "admin_job", fields, COUNT(fields));
}

static bare_status load_jobs(bare_tx *tx, void *context)
{
    dashboard *view = context;
    bare_status status = operator_allowed(tx, view->operator_id);
    if (status != BARE_OK) return status;
    return bare_tx_query(tx, "SELECT id,kind,state,attempts FROM bare_jobs ORDER BY id DESC LIMIT 50",
                         NULL, 0, job_row, &view->jobs);
}

static bare_status activity_rows(bare_request *request, rows *activity)
{
    bare_trace records[25];
    size_t count = bare_request_traces(request, records, COUNT(records));
    for (size_t i = 0; i < count; ++i) {
        const bare_trace *trace = &records[i];
        char id[24], status[24], recv[24], queue[24], handle[24], send[24];
        const bare_html_field fields[] = {
            FIELD("id", number(id, trace->id)), FIELD("method", app_string(bare_method_name(trace->method))),
            FIELD("trace_id", app_string(trace->trace_id)),
            FIELD("route", app_string(trace->route[0] ? trace->route : "(unmatched)")),
            FIELD("status", trace->status ? number(status, (uint64_t)trace->status) : BARE_STR("—")),
            FIELD("receive", number(recv, trace->receive_ms)), FIELD("queue", number(queue, trace->queue_ms)),
            FIELD("handle", number(handle, trace->handler_ms)), FIELD("send", number(send, trace->send_ms)),
            FIELD("result", trace->cancelled ? BARE_STR("Cancelled") : BARE_STR("Complete")),
        };
        bare_status result = append_row(activity, "admin_trace", fields, COUNT(fields));
        if (result != BARE_OK) return result;
    }
    return BARE_OK;
}

static bare_status begin_view(bare_request *request, dashboard *view)
{
    app_state *app = bare_request_app_context(request);
    const actor *identity = bare_request_actor(request);
    if (!app->admin_enabled || !identity || identity->api) return BARE_NOT_FOUND;
    *view = (dashboard){.operator_id = identity->user_id};
    return BARE_OK;
}

static rows make_rows(bare_request *request)
{
    const size_t capacity = 48 * 1024;
    return (rows){.request = request, .data = bare_request_alloc(request, capacity), .capacity = capacity};
}

static bare_response *admin_page(bare_request *request, const char *view,
                                 const bare_html_field *fields, size_t count)
{
    bare_str result;
    bare_status status = web_view(request, view, fields, count, &result);
    if (status != BARE_OK) return web_error(request, status);
    if (!bare_htmx_fragment(request))
        return web_frame(request, 200, BARE_STR("Operations"), result, "admin_layout");
    bare_response *response = bare_reply(request, 200, "text/html; charset=utf-8", result);
    return bare_htmx_vary(response) == BARE_OK ? response : bare_error(request, BARE_INTERNAL);
}

static bare_status render_activity(bare_request *request, bare_str *content)
{
    rows activity = make_rows(request);
    if (!activity.data) return BARE_INTERNAL;
    bare_status status = activity_rows(request, &activity);
    if (status != BARE_OK) return status;
    bare_str views = {activity.data, activity.length};
    const bare_html_field fields[] = {MARKUP("traces", views),
        FIELD("empty", activity.length ? BARE_STR("") : BARE_STR("No completed requests yet."))};
    return web_view(request, "admin_activity", fields, COUNT(fields), content);
}

bare_response *web_admin(bare_request *request)
{
    dashboard view;
    bare_status status = begin_view(request, &view);
    app_state *app = bare_request_app_context(request);
    if (status == BARE_OK) status = bare_db_read(app->db, request, load_summary, &view);
    bare_str activity;
    if (status == BARE_OK) status = render_activity(request, &activity);
    if (status != BARE_OK) return web_error(request, status);
    bare_metrics metrics = bare_request_metrics(request);
    char spaces[24], users[24], pending[24], failed[24], completed[24], sockets[24], queued[24];
    const bare_html_field fields[] = {
        FIELD("workspaces", number(spaces, view.workspaces)), FIELD("users", number(users, view.users)),
        FIELD("pending", number(pending, view.pending)), FIELD("failed", number(failed, view.failed)),
        FIELD("completed", number(completed, metrics.completed)), FIELD("sockets", number(sockets, metrics.connections)),
        FIELD("queue", number(queued, metrics.queued)), MARKUP("activity", activity),
    };
    return admin_page(request, "admin_overview", fields, COUNT(fields));
}

bare_response *web_admin_activity(bare_request *request)
{
    dashboard view;
    bare_status status = begin_view(request, &view);
    app_state *app = bare_request_app_context(request);
    if (status == BARE_OK) status = bare_db_read(app->db, request, load_summary, &view);
    if (status != BARE_OK) return web_error(request, status);
    bare_str activity;
    status = render_activity(request, &activity);
    if (status != BARE_OK) return web_error(request, status);
    if (!bare_htmx_fragment(request))
        return web_frame(request, 200, BARE_STR("Request activity"), activity, "admin_layout");
    bare_response *response = bare_reply(request, 200, "text/html; charset=utf-8", activity);
    return bare_htmx_vary(response) == BARE_OK ? response : bare_error(request, BARE_INTERNAL);
}

bare_response *web_admin_jobs(bare_request *request)
{
    dashboard view;
    bare_status status = begin_view(request, &view);
    if (status != BARE_OK) return web_error(request, status);
    view.jobs = make_rows(request);
    if (!view.jobs.data) return web_error(request, BARE_INTERNAL);
    app_state *app = bare_request_app_context(request);
    status = bare_db_read(app->db, request, load_jobs, &view);
    if (status != BARE_OK) return web_error(request, status);
    bare_str jobs = {view.jobs.data, view.jobs.length};
    const bare_html_field fields[] = {MARKUP("jobs", jobs),
        FIELD("empty", view.jobs.length ? BARE_STR("") : BARE_STR("No jobs in the queue."))};
    return admin_page(request, "admin_jobs", fields, COUNT(fields));
}

static bare_str utc_time(char out[24], bare_value value)
{
    time_t time = (time_t)value.i64;
    struct tm utc;
    if (value.type == BARE_NULL || !gmtime_r(&time, &utc)) return BARE_STR("—");
    size_t count = strftime(out, 24, "%Y-%m-%d %H:%M UTC", &utc);
    return count ? (bare_str){out, count} : BARE_STR("—");
}

static bare_status schedule_row(const bare_row *row, void *context)
{
    char every[24], next[24], last[24], missed[24], skipped[24];
    const bare_html_field fields[] = {
        FIELD("name", bare_row_get(row, 0).bytes),
        FIELD("interval", number(every, (uint64_t)bare_row_get(row, 1).i64)),
        FIELD("next", utc_time(next, bare_row_get(row, 2))),
        FIELD("last", utc_time(last, bare_row_get(row, 3))),
        FIELD("missed", number(missed, (uint64_t)bare_row_get(row, 4).i64)),
        FIELD("skipped", number(skipped, (uint64_t)bare_row_get(row, 5).i64)),
    };
    return append_row(context, "admin_schedule", fields, COUNT(fields));
}

static bare_status load_schedules(bare_tx *tx, void *context)
{
    dashboard *view = context;
    bare_status status = operator_allowed(tx, view->operator_id);
    return status == BARE_OK ? app_schedule_rows(tx, schedule_row, &view->jobs) : status;
}

bare_response *web_admin_schedules(bare_request *request)
{
    dashboard view;
    bare_status status = begin_view(request, &view);
    if (status != BARE_OK) return web_error(request, status);
    view.jobs = make_rows(request);
    if (!view.jobs.data) return web_error(request, BARE_INTERNAL);
    app_state *app = bare_request_app_context(request);
    status = bare_db_read(app->db, request, load_schedules, &view);
    if (status != BARE_OK) return web_error(request, status);
    const bare_html_field fields[] = {
        MARKUP("rows", ((bare_str){view.jobs.data, view.jobs.length})),
        FIELD("empty", view.jobs.length ? BARE_STR("") : BARE_STR("No schedules have been registered by a worker.")),
    };
    return admin_page(request, "admin_schedules", fields, COUNT(fields));
}

typedef struct {
    rows output;
    int64_t operator_id, last_id;
    size_t count;
    bare_audit_filter filter;
} audit_view;

static bare_status audit_row(int64_t id, const bare_audit_event *event, void *context)
{
    audit_view *view = context;
    if (++view->count == view->filter.limit) return BARE_OK;
    view->last_id = id;
    char timestamp[24], user[24];
    bare_str link = {0};
    if (app_slug(event->target) && (app_equals(event->action, "flag.changed") ||
        app_equals(event->action, "flag.override-changed"))) {
        const bare_html_field target[] = {FIELD("flag", event->target)};
        bare_status status = web_view(view->output.request, "admin_rollout_link", target, COUNT(target), &link);
        if (status != BARE_OK) return status;
    }
    const bare_html_field fields[] = {
        FIELD("time", utc_time(timestamp, bare_i64(event->at))),
        FIELD("actor", app_string(bare_audit_actor_name(event->actor))),
        FIELD("actor_id", event->actor_id ? number(user, (uint64_t)event->actor_id) : BARE_STR("—")),
        FIELD("workspace", event->workspace.len ? event->workspace : BARE_STR("—")),
        FIELD("action", event->action), FIELD("target", link.len ? BARE_STR("") : event->target), MARKUP("link", link),
    };
    return append_row(&view->output, "admin_audit_event", fields, COUNT(fields));
}

static bare_status load_audit(bare_tx *tx, void *context)
{
    audit_view *view = context;
    bare_status status = operator_allowed(tx, view->operator_id);
    return status == BARE_OK ? bare_audit_read(tx, &view->filter, audit_row, view) : status;
}

bare_response *web_admin_audit(bare_request *request)
{
    dashboard admin;
    bare_status status = begin_view(request, &admin);
    if (status != BARE_OK) return web_error(request, status);
    admin_audit_input input;
    status = admin_audit_input_bind(request, &input);
    if (status != BARE_OK || (input.workspace.len && !app_slug(input.workspace)))
        return web_error(request, BARE_BAD_INPUT);
    audit_view view = {.output = make_rows(request), .operator_id = admin.operator_id,
        .filter = {.workspace = input.workspace, .action = input.action, .before_id = input.before, .limit = 51}};
    if (!view.output.data) return web_error(request, BARE_INTERNAL);
    app_state *app = bare_request_app_context(request);
    status = bare_db_read(app->db, request, load_audit, &view);
    if (status != BARE_OK) return web_error(request, status == BARE_INVALID ? BARE_BAD_INPUT : status);
    bare_str older = {0};
    if (view.count == view.filter.limit) {
        char cursor[24];
        const bare_html_field query[] = {FIELD("before", number(cursor, (uint64_t)view.last_id)),
            FIELD("workspace", input.workspace), FIELD("action", input.action)};
        status = web_view(request, "admin_audit_next", query, COUNT(query), &older);
        if (status != BARE_OK) return web_error(request, status);
    }
    const bare_html_field fields[] = {
        FIELD("workspace", input.workspace), FIELD("action", input.action), MARKUP("older", older),
        MARKUP("rows", ((bare_str){view.output.data, view.output.length})),
        FIELD("empty", view.count ? BARE_STR("") : BARE_STR("No audit events match.")),
    };
    return admin_page(request, "admin_audit", fields, COUNT(fields));
}

typedef struct {
    int64_t operator_id;
    rows output;
    bare_rollout_rule rule;
    bare_str after;
    char last[41];
    size_t count;
} rollout_view;

static bare_status rollout_row(const bare_rollout_rule *rule, void *context)
{
    rollout_view *view = context;
    if (++view->count == 26) return BARE_OK;
    memcpy(view->last, rule->subject.data, rule->subject.len);
    view->last[rule->subject.len] = 0;
    bare_rollout_decision decision;
    bare_status status = bare_rollout_evaluate(rule, &decision);
    if (status != BARE_OK) return status;
    char bucket[24], points[24], expiry[24];
    const bare_html_field fields[] = {FIELD("workspace", rule->subject),
        FIELD("enabled", app_string(decision.enabled ? "On" : "Off")),
        FIELD("bucket", number(bucket, decision.bucket)), FIELD("points", number(points, rule->basis_points)),
        FIELD("source", app_string(bare_rollout_source_name(decision.source))),
        FIELD("expires", rule->expires_at ? utc_time(expiry, bare_i64(rule->expires_at)) : BARE_STR("—")),
        FIELD("expired", decision.override_expired ? BARE_STR("Expired") : BARE_STR(""))};
    return append_row(&view->output, "admin_rollout_row", fields, COUNT(fields));
}

static bare_status load_rollout(bare_tx *tx, void *context)
{
    rollout_view *view = context;
    bare_status status = operator_allowed(tx, view->operator_id);
    return status == BARE_OK ? app_flag_cohort(tx, view->rule, view->after, 26, rollout_row, view) : status;
}

bare_response *web_admin_rollout(bare_request *request)
{
    dashboard admin;
    bare_status status = begin_view(request, &admin);
    if (status != BARE_OK) return web_error(request, status);
    admin_rollout_input input;
    status = admin_rollout_input_bind(request, &input);
    if (status != BARE_OK) return web_error(request, status);
    app_state *app = bare_request_app_context(request);
    rollout_view view = {.operator_id = admin.operator_id, .output = make_rows(request), .after = input.after,
        .rule = {.feature = input.flag, .now = app_now(app), .default_enabled = app_equals(input.flag, "issue-search")}};
    if (!view.output.data) return web_error(request, BARE_INTERNAL);
    status = bare_db_read(app->db, request, load_rollout, &view);
    if (status != BARE_OK) return web_error(request, status);
    bare_str next = {0};
    if (view.count == 26) {
        const bare_html_field fields[] = {FIELD("flag", input.flag), FIELD("after", app_string(view.last))};
        status = web_view(request, "admin_rollout_next", fields, COUNT(fields), &next);
        if (status != BARE_OK) return web_error(request, status);
    }
    const bare_html_field fields[] = {FIELD("flag", input.flag), MARKUP("next", next),
        FIELD("empty", view.count ? BARE_STR("") : BARE_STR("No workspaces on this page.")),
        MARKUP("rows", ((bare_str){view.output.data, view.output.length}))};
    return admin_page(request, "admin_rollout", fields, COUNT(fields));
}

typedef struct { int64_t operator_id, job_id, now; } retry_job;

static bare_status retry_failed(bare_tx *tx, void *context)
{
    const retry_job *job = context;
    bare_status status = operator_allowed(tx, job->operator_id);
    if (status == BARE_OK) status = bare_job_retry(tx, job->job_id, job->now);
    return status == BARE_OK ? app_audit_id(tx, job->now, job->operator_id, (bare_str){0},
                                           AUDIT_JOB_RETRIED, job->job_id) : status;
}

bare_response *web_admin_retry(bare_request *request)
{
    dashboard view;
    bare_status status = begin_view(request, &view);
    if (status != BARE_OK) return web_error(request, status);
    job_retry_input input;
    status = job_retry_input_bind(request, &input);
    if (status != BARE_OK || input.job_id <= 0) return web_error(request, BARE_BAD_INPUT);
    if (!app_csrf(bare_request_actor(request), input.csrf)) return web_error(request, BARE_FORBIDDEN);
    app_state *app = bare_request_app_context(request);
    retry_job job = {.operator_id = view.operator_id, .job_id = input.job_id, .now = app_now(app)};
    status = bare_db_write(app->db, request, retry_failed, &job);
    return status == BARE_OK ? bare_htmx_redirect(request, "/admin/jobs") : web_error(request, status);
}
