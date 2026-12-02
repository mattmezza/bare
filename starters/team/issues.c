#include "app.h"
#include "workspace_controls.h"

#include <stdio.h>
#include <stdlib.h>
#include <inttypes.h>
#include <string.h>

bool issues_policy(const issue_policy *policy, const issue_record *issue)
{
    bare_str scope = policy->workspace;
    bare_str workspace = issue->value.workspace_id;
    if (policy->role == ROLE_NONE || !scope.data || !workspace.data ||
        scope.len != workspace.len || memcmp(scope.data, workspace.data, scope.len) ||
        (policy->actor.api && !app_equals(workspace, policy->actor.workspace)))
        return false;
    bool own_issue = policy->actor.user_id == issue->author;
    bool elevated = policy->role >= ROLE_ADMIN;
    if (policy->action == ISSUE_READ) return !issue->value.private || own_issue || elevated;
    if (policy->action == ISSUE_WRITE || policy->action == ISSUE_DELETE)
        return app_equals(issue->value.status, "draft") && (own_issue || elevated);
    return false;
}

static bare_status read_issue(const bare_row *row, void *argument)
{
    issue_record *record = argument;
    bare_status status = app_copy_column(row, 0, record->workspace, sizeof(record->workspace));
    if (status == BARE_OK) status = app_copy_column(row, 1, record->slug, sizeof(record->slug));
    if (status == BARE_OK) status = app_copy_column(row, 2, record->title, sizeof(record->title));
    if (status == BARE_OK) status = app_copy_column(row, 3, record->status, sizeof(record->status));
    if (status == BARE_OK) status = app_copy_column(row, 7, record->revision, sizeof(record->revision));
    if (status != BARE_OK) return status;
    record->author = bare_row_get(row, 4).i64;
    record->value = (issue_output){.workspace_id = app_string(record->workspace),
        .issue_id = app_string(record->slug), .title = app_string(record->title),
        .status = app_string(record->status), .private = bare_row_get(row, 5).i64 != 0,
        .priority = bare_row_get(row, 6).i64};
    return BARE_OK;
}

static bare_status fetch_issue(bare_tx *tx, bare_str workspace, bare_str slug,
                               issue_policy *policy, issue_record *issue)
{
    *issue = (issue_record){0};
    const bare_value values[] = {bare_text(workspace), bare_text(slug)};
    bare_status status = bare_tx_query(tx,
        "SELECT workspace,slug,title,status,author_id,private,priority,revision FROM issues"
        " WHERE workspace=?1 AND slug=?2", values, 2, read_issue, issue);
    if (status != BARE_OK) return status;
    issue_action action = policy->action;
    policy->action = ISSUE_READ;
    bool visible = issue->author > 0 && issues_policy(policy, issue);
    policy->action = action;
    if (!visible) return BARE_NOT_FOUND;
    return issues_policy(policy, issue) ? BARE_OK : BARE_FORBIDDEN;
}

typedef struct {
    const actor *identity;
    bare_str workspace, slug;
    issue_record *issue;
} issue_read;

static bare_status read_tx(bare_tx *tx, void *context)
{
    issue_read *input = context;
    issue_policy policy = {.actor = *input->identity, .workspace = input->workspace, .action = ISSUE_READ};
    bare_status status = app_membership(tx, input->identity, input->workspace, &policy.role);
    if (status != BARE_OK) return status;
    return fetch_issue(tx, input->workspace, input->slug, &policy, input->issue);
}

bare_status issues_read_visible(app_state *app, bare_request *request, const actor *identity,
                                const issue_show_input *input, issue_record *issue)
{
    if (!identity || !app_slug(input->workspace_id) || !app_slug(input->issue_id))
        return BARE_NOT_FOUND;
    issue_read query = {identity, input->workspace_id, input->issue_id, issue};
    return bare_db_read(app->db, request, read_tx, &query);
}

typedef struct {
    const actor *identity;
    const issue_list_input *input;
    issue_record *issues;
    size_t count, limit;
    bool *search_enabled;
    int64_t now;
} issue_list;

static bare_status read_list_row(const bare_row *row, void *context)
{
    issue_list *list = context;
    if (list->count == list->limit) return BARE_INTERNAL;
    return read_issue(row, &list->issues[list->count++]);
}

static bare_status search_issues(bare_tx *tx, issue_list *list, const bare_value *filters)
{
    bare_str query = list->input->q;
    char phrase[162] = "\"";
    size_t length = 1;
    for (size_t i = 0; i < query.len; ++i) {
        unsigned char c = (unsigned char)query.data[i];
        if (c < 32 || c == 127) return BARE_BAD_INPUT;
        if (c == '"') phrase[length++] = '"';
        phrase[length++] = (char)c;
    }
    phrase[length++] = '"';
    const bare_value values[] = {filters[0], filters[1], filters[2], filters[3], filters[4], filters[5],
                                  bare_text((bare_str){phrase, length})};
#define SEARCH_SELECT \
    "SELECT i.workspace,i.slug,i.title,i.status,i.author_id,i.private,i.priority,i.revision" \
    " FROM issue_search JOIN issues i ON i.rowid=issue_search.rowid" \
    " WHERE issue_search MATCH ?7 AND i.workspace=?1 AND (i.private=0 OR i.author_id=?2 OR ?3=1)" \
    " AND (?5='' OR i.status=?5)"
    const char *sql = app_equals(list->input->sort, "-slug") ?
        SEARCH_SELECT " AND (?4='' OR i.slug<?4) ORDER BY i.slug DESC LIMIT ?6" :
        SEARCH_SELECT " AND i.slug>?4 ORDER BY i.slug LIMIT ?6";
#undef SEARCH_SELECT
    return bare_tx_query(tx, sql, values, 7, read_list_row, list);
}

static bare_status list_tx(bare_tx *tx, void *context)
{
    issue_list *list = context;
    const issue_list_input *input = list->input;
    workspace_role role;
    bare_status status = app_membership(tx, list->identity, input->workspace_id, &role);
    if (status != BARE_OK) return status;
    if (input->has_q || list->search_enabled) {
        bool enabled;
        status = app_flag_enabled(tx, input->workspace_id, BARE_STR("issue-search"), list->now, true, &enabled);
        if (status != BARE_OK) return status;
        if (list->search_enabled) *list->search_enabled = enabled;
        if (input->has_q && !enabled) return BARE_NOT_FOUND;
    }
    const bare_value values[] = {bare_text(input->workspace_id), bare_i64(list->identity->user_id),
        bare_i64(role >= ROLE_ADMIN), bare_text(input->after), bare_text(input->status),
        bare_i64((int64_t)list->limit)};
    if (input->has_q) return search_issues(tx, list, values);
    const char *sql = app_equals(input->sort, "-slug") ?
        "SELECT workspace,slug,title,status,author_id,private,priority,revision FROM issues"
        " WHERE workspace=?1 AND (private=0 OR author_id=?2 OR ?3=1)"
        " AND (?4='' OR slug<?4) AND (?5='' OR status=?5) ORDER BY slug DESC LIMIT ?6" :
        "SELECT workspace,slug,title,status,author_id,private,priority,revision FROM issues"
        " WHERE workspace=?1 AND (private=0 OR author_id=?2 OR ?3=1)"
        " AND slug>?4 AND (?5='' OR status=?5) ORDER BY slug LIMIT ?6";
    return bare_tx_query(tx, sql, values, 6, read_list_row, list);
}

bare_status issues_list_visible(app_state *app, bare_request *request, const actor *identity,
                                const issue_list_input *input, issue_record *issues, size_t capacity,
                                size_t *count, bool *search_enabled)
{
    *count = 0;
    if (!identity || !app_slug(input->workspace_id)) return BARE_NOT_FOUND;
    if (!capacity || capacity > 50 || issue_list_input_validate(input, NULL) != BARE_OK ||
        (input->has_limit && input->limit > (int64_t)capacity))
        return BARE_BAD_INPUT;
    issue_list list = {.identity = identity, .input = input, .issues = issues,
        .limit = input->has_limit ? (size_t)input->limit : capacity, .search_enabled = search_enabled, .now = app_now(app)};
    bare_status status = bare_db_read(app->db, request, list_tx, &list);
    if (status == BARE_OK) *count = list.count;
    return status;
}

typedef struct {
    app_state *app;
    const actor *identity;
    bare_request *request;
    bare_str workspace, slug, title, revision;
    issue_record *issue;
    bare_write_result *receipt;
    issue_policy policy;
    bool privacy, change_privacy, create, remove;
} issue_change;

static bare_status enqueue_change(bare_tx *tx, const issue_change *change)
{
    char text[83];
    memcpy(text, change->workspace.data, change->workspace.len);
    text[change->workspace.len] = '/';
    memcpy(text + change->workspace.len + 1, change->slug.data, change->slug.len);
    return bare_job_enqueue(tx, &(bare_job_input){.kind = BARE_STR("issue_changed"),
        .payload = {text, change->workspace.len + change->slug.len + 1},
        .locale = app_string(change->app->default_locale), .available_at = app_now(change->app),
        .max_attempts = 5, .parent = bare_request_trace(change->request)});
}

static bare_status enqueue_webhook(bare_tx *tx, const issue_change *change)
{
    if (!change->app->webhooks.send || change->issue->value.private) return BARE_OK;
    char body[130];
    int size = snprintf(body, sizeof(body), "{\"workspace_id\":\"%.*s\",\"issue_id\":\"%.*s\"}",
                        (int)change->workspace.len, change->workspace.data,
                        (int)change->slug.len, change->slug.data);
    if (size <= 0 || (size_t)size >= sizeof(body)) return BARE_INTERNAL;
    bare_str topic = app_string(change->remove ? "issue.deleted" : change->create ? "issue.created" : "issue.updated");
    return bare_webhook_enqueue(tx, &(bare_webhook_event){
        .topic = topic, .json = {body, (size_t)size}, .available_at = app_now(change->app), .max_attempts = 8,
    });
}

static bare_status authorize_change(bare_tx *tx, issue_change *change)
{
    bare_status status = fetch_issue(tx, change->workspace, change->slug, &change->policy, change->issue);
    if (status == BARE_OK && change->change_privacy &&
        change->privacy != change->issue->value.private && change->policy.role != ROLE_OWNER)
        return BARE_FORBIDDEN;
    return status;
}

static bare_status apply_change(bare_tx *tx, void *context, bare_write_result *receipt)
{
    issue_change *change = context;
    bare_status status;
    if (!change->create) {
        status = authorize_change(tx, change);
        if (status != BARE_OK) return status;
        bare_str current = app_string(change->issue->revision);
        status = change->request && change->identity->api ? bare_if_match(change->request, current)
                                       : bare_revision_match(change->revision, current);
        if (status != BARE_OK) return status;
    }
    const bare_value values[] = {bare_text(change->workspace), bare_text(change->slug),
        bare_text(change->title), bare_i64(change->privacy), bare_i64(change->identity->user_id),
        bare_i64(change->change_privacy)};
    if (change->create) {
        status = app_quota_issue(tx, change->workspace);
        if (status != BARE_OK) return status;
        status = bare_tx_exec(tx,
            "INSERT INTO issues(workspace,slug,title,private,author_id,status)"
            " VALUES(?1,?2,?3,?4,?5,'draft')", values, 5, NULL);
    } else if (change->remove) {
        status = bare_tx_exec(tx, "DELETE FROM issues WHERE workspace=?1 AND slug=?2 AND status='draft'",
                              values, 2, NULL);
    } else {
        status = bare_tx_exec(tx, "UPDATE issues SET title=?3,private=CASE WHEN ?5 THEN ?4 ELSE private END"
            " WHERE workspace=?1 AND slug=?2 AND status='draft'",
            (bare_value[]){values[0], values[1], values[2], values[3], values[5]}, 5, NULL);
    }
    if (status != BARE_OK) return status;
    status = enqueue_change(tx, change);
    if (status == BARE_OK && !change->remove) {
        change->policy.action = ISSUE_READ;
        status = fetch_issue(tx, change->workspace, change->slug, &change->policy, change->issue);
    }
    if (status == BARE_OK) status = enqueue_webhook(tx, change);
    if (status != BARE_OK || !receipt || change->remove) return status;
    size_t length = 0;
    char *json = bare_json_encode(&issue_output_spec, &change->issue->value, &length);
    if (!json || length > sizeof(receipt->bytes) - 32) status = BARE_INTERNAL;
    if (status == BARE_OK) {
        memcpy(receipt->bytes, change->issue->revision, 32);
        memcpy(receipt->bytes + 32, json, length);
        receipt->length = 32 + length;
    }
    free(json);
    return status;
}

static bare_status change_tx(bare_tx *tx, void *context)
{
    issue_change *change = context;
    change->policy = (issue_policy){.actor = *change->identity, .workspace = change->workspace,
        .action = change->remove ? ISSUE_DELETE : ISSUE_WRITE};
    bare_status status = app_membership(tx, change->identity, change->workspace, &change->policy.role);
    if (status != BARE_OK) return status;
    bare_str key = change->receipt ? bare_request_header(change->request, "Idempotency-Key") : (bare_str){0};
    if (!key.data) return apply_change(tx, change, NULL);
    char scope[80];
    snprintf(scope, sizeof(scope), "issues/%.*s/%" PRId64, (int)change->workspace.len,
             change->workspace.data, change->identity->user_id);
    unsigned char fingerprint[BARE_FINGERPRINT_BYTES];
    status = bare_write_fingerprint(change->request, fingerprint);
    if (status != BARE_OK) return status;
    const bare_idempotency options = {.scope = app_string(scope), .key = key, .fingerprint = fingerprint,
        .now = app_now(change->app), .ttl_seconds = 86400};
    status = bare_idempotent_write(tx, &options, apply_change, change, change->receipt);
    if (status != BARE_OK || !change->receipt->replayed || change->remove) return status;
    /* A replay must also be allowed to disclose the original snapshot. */
    change->policy.action = change->create ? ISSUE_READ : ISSUE_WRITE;
    status = authorize_change(tx, change);
    if (status != BARE_OK) return status;
    /* Do not replay a previously private record after it is replaced. */
    return change->receipt->length > 32 &&
           !memcmp(change->issue->revision, change->receipt->bytes, 32) ? BARE_OK : BARE_CONFLICT;
}

static bool title_controls_allowed(bare_str title)
{
    for (size_t i = 0; i < title.len; ++i) {
        unsigned char c = (unsigned char)title.data[i];
        if (c < 32 || c == 127) return false;
    }
    return true;
}

static bare_status change_issue(bare_request *request, issue_change *change)
{
    if (!change->identity || !app_slug(change->workspace) || !app_slug(change->slug))
        return BARE_NOT_FOUND;
    change->request = request;
    if (change->receipt) *change->receipt = (bare_write_result){0};
    return bare_db_write(change->app->db, request, change_tx, change);
}

bare_status issues_update(app_state *app, bare_request *request, const actor *identity,
                          const issue_update_input *input, issue_record *issue, bare_write_result *receipt)
{
    if (issue_update_input_validate(input, NULL) != BARE_OK || !title_controls_allowed(input->title))
        return BARE_BAD_INPUT;
    issue_change change = {.app = app, .identity = identity, .workspace = input->workspace_id,
        .slug = input->issue_id, .title = input->title, .issue = issue, .receipt = receipt,
        .revision = input->revision, .privacy = input->private, .change_privacy = input->has_private};
    return change_issue(request, &change);
}

bare_status issues_create(app_state *app, bare_request *request, const actor *identity,
                          const issue_create_input *input, issue_record *issue, bare_write_result *receipt)
{
    if (issue_create_input_validate(input, NULL) != BARE_OK || !title_controls_allowed(input->title))
        return BARE_BAD_INPUT;
    issue_change change = {.app = app, .identity = identity, .workspace = input->workspace_id,
        .slug = input->issue_id, .title = input->title, .issue = issue, .receipt = receipt,
        .privacy = input->has_private && input->private, .create = true};
    return change_issue(request, &change);
}

bare_status issues_delete(app_state *app, bare_request *request, const actor *identity,
                          const issue_show_input *input, bare_str revision, bare_write_result *receipt)
{
    issue_record issue;
    issue_change change = {.app = app, .identity = identity, .workspace = input->workspace_id,
        .slug = input->issue_id, .revision = revision, .issue = &issue, .remove = true, .receipt = receipt};
    return change_issue(request, &change);
}
