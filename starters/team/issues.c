#include "app.h"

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
        "SELECT workspace,slug,title,status,author_id,private,priority FROM issues"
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
} issue_list;

static bare_status read_list_row(const bare_row *row, void *context)
{
    issue_list *list = context;
    if (list->count == list->limit) return BARE_INTERNAL;
    return read_issue(row, &list->issues[list->count++]);
}

static bare_status list_tx(bare_tx *tx, void *context)
{
    issue_list *list = context;
    const issue_list_input *input = list->input;
    workspace_role role;
    bare_status status = app_membership(tx, list->identity, input->workspace_id, &role);
    if (status != BARE_OK) return status;
    const bare_value values[] = {bare_text(input->workspace_id), bare_i64(list->identity->user_id),
        bare_i64(role >= ROLE_ADMIN), bare_text(input->after), bare_text(input->status),
        bare_i64((int64_t)list->limit)};
    const char *sql = app_equals(input->sort, "-slug") ?
        "SELECT workspace,slug,title,status,author_id,private,priority FROM issues"
        " WHERE workspace=?1 AND (private=0 OR author_id=?2 OR ?3=1)"
        " AND (?4='' OR slug<?4) AND (?5='' OR status=?5) ORDER BY slug DESC LIMIT ?6" :
        "SELECT workspace,slug,title,status,author_id,private,priority FROM issues"
        " WHERE workspace=?1 AND (private=0 OR author_id=?2 OR ?3=1)"
        " AND slug>?4 AND (?5='' OR status=?5) ORDER BY slug LIMIT ?6";
    return bare_tx_query(tx, sql, values, 6, read_list_row, list);
}

bare_status issues_list_visible(app_state *app, bare_request *request, const actor *identity,
                                const issue_list_input *input, issue_record *issues, size_t capacity,
                                size_t *count)
{
    *count = 0;
    if (!identity || !app_slug(input->workspace_id)) return BARE_NOT_FOUND;
    if (!capacity || capacity > 50 || (input->has_after && !app_slug(input->after)) ||
        (input->has_sort && !app_equals(input->sort, "slug") && !app_equals(input->sort, "-slug")) ||
        (input->has_status && !app_equals(input->status, "draft") && !app_equals(input->status, "open")) ||
        (input->has_limit && (input->limit <= 0 || input->limit > (int64_t)capacity)))
        return BARE_BAD_INPUT;
    issue_list list = {identity, input, issues, 0, input->has_limit ? (size_t)input->limit : capacity};
    bare_status status = bare_db_read(app->db, request, list_tx, &list);
    if (status == BARE_OK) *count = list.count;
    return status;
}

typedef struct {
    app_state *app;
    const actor *identity;
    bare_str workspace, slug, title;
    issue_record *issue;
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
        .max_attempts = 5});
}

static bare_status change_tx(bare_tx *tx, void *context)
{
    issue_change *change = context;
    issue_policy policy = {.actor = *change->identity, .workspace = change->workspace,
                           .action = change->remove ? ISSUE_DELETE : ISSUE_WRITE};
    bare_status status = app_membership(tx, change->identity, change->workspace, &policy.role);
    if (status != BARE_OK) return status;
    if (!change->create) {
        status = fetch_issue(tx, change->workspace, change->slug, &policy, change->issue);
        if (status != BARE_OK) return status;
        if (change->change_privacy && change->privacy != change->issue->value.private &&
            policy.role != ROLE_OWNER) return BARE_FORBIDDEN;
    }
    const bare_value values[] = {bare_text(change->workspace), bare_text(change->slug),
        bare_text(change->title), bare_i64(change->privacy), bare_i64(change->identity->user_id),
        bare_i64(change->change_privacy)};
    if (change->create) {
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
    if (status != BARE_OK || change->remove) return status;
    policy.action = ISSUE_READ;
    return fetch_issue(tx, change->workspace, change->slug, &policy, change->issue);
}

static bool valid_title(bare_str title)
{
    if (!title.data || !title.len || title.len > 80) return false;
    bool visible = false;
    for (size_t i = 0; i < title.len; ++i) {
        unsigned char c = (unsigned char)title.data[i];
        if (c < 32 || c == 127) return false;
        if (c != ' ') visible = true;
    }
    return visible;
}

static bare_status change_issue(bare_request *request, issue_change *change)
{
    if (!change->identity || !app_slug(change->workspace) || !app_slug(change->slug))
        return BARE_NOT_FOUND;
    if (!change->remove && !valid_title(change->title)) return BARE_BAD_INPUT;
    return bare_db_write(change->app->db, request, change_tx, change);
}

bare_status issues_update(app_state *app, bare_request *request, const actor *identity,
                          const issue_update_input *input, issue_record *issue)
{
    issue_change change = {.app = app, .identity = identity, .workspace = input->workspace_id,
        .slug = input->issue_id, .title = input->title, .issue = issue,
        .privacy = input->private, .change_privacy = input->has_private};
    return change_issue(request, &change);
}

bare_status issues_create(app_state *app, bare_request *request, const actor *identity,
                          const issue_create_input *input, issue_record *issue)
{
    issue_change change = {.app = app, .identity = identity, .workspace = input->workspace_id,
        .slug = input->issue_id, .title = input->title, .issue = issue,
        .privacy = input->has_private && input->private, .create = true};
    return change_issue(request, &change);
}

bare_status issues_delete(app_state *app, bare_request *request, const actor *identity,
                          const issue_show_input *input)
{
    issue_record issue;
    issue_change change = {.app = app, .identity = identity, .workspace = input->workspace_id,
        .slug = input->issue_id, .issue = &issue, .remove = true};
    return change_issue(request, &change);
}
