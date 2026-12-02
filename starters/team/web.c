#include "app.h"
#include "storage_jobs.h"
#include "embedded.h"
#ifdef BARE_DEV
#include "dev.h"
#endif

#include <stdio.h>
#include <string.h>

#define FIELD(key, text) {.name = (key), .value = (text)}
#define MARKUP(key, text) {.name = (key), .value = (text), .trusted_html = true}
#define COUNT(a) (sizeof(a) / sizeof(*(a)))

static const bare_templates *templates(bare_request *request)
{
#ifdef BARE_DEV
    return app_dev_templates(request);
#else
    (void)request;
    return &app_templates;
#endif
}

bare_status web_view(bare_request *request, const char *name, const bare_html_field *fields,
                     size_t count, bare_str *output)
{
    return bare_html_render(request, templates(request), name, fields, count, output);
}

bare_response *web_frame(bare_request *request, int code, bare_str title, bare_str content, const char *frame)
{
    app_state *app = bare_request_app_context(request);
    const actor *identity = bare_request_actor(request);
    bare_str controls = {0};
    if (identity) {
        const bare_html_field fields[] = {FIELD("csrf", app_string(identity->csrf))};
        if (web_view(request, "session_controls", fields, COUNT(fields), &controls) != BARE_OK)
            return bare_error(request, BARE_INTERNAL);
    }
    bare_str reload = {0};
#ifdef BARE_DEV
    reload = app_dev_injection(request);
#endif
    const bare_html_field layout[] = {FIELD("title", title), MARKUP("content", content),
        FIELD("locale", app_string(app->default_locale)), MARKUP("session_controls", controls), MARKUP("reload", reload)};
    bare_response *response = bare_html(request, code, templates(request), frame, layout, COUNT(layout));
    if (bare_htmx_vary(response) != BARE_OK) return bare_error(request, BARE_INTERNAL);
    bare_response_header(response, "Content-Security-Policy",
        "default-src 'self'; object-src 'none'; base-uri 'none'; frame-ancestors 'none'; form-action 'self'");
    bare_response_header(response, "Referrer-Policy", "same-origin");
#ifdef BARE_DEV
    if (app_dev_cookie(request, response) != BARE_OK) return bare_error(request, BARE_INTERNAL);
#endif
    return response;
}

static bare_response *page(bare_request *request, int code, bare_str title, bare_str content)
{
    return web_frame(request, code, title, content, "layout");
}

static bare_response *full(bare_request *request, int code, bare_str title, const char *name,
                           const bare_html_field *fields, size_t count)
{
    bare_str content;
    if (web_view(request, name, fields, count, &content) != BARE_OK)
        return bare_error(request, BARE_INTERNAL);
    return page(request, code, title, content);
}

bare_response *web_error(bare_request *request, bare_status status)
{
    const bare_route *route = bare_request_route(request);
    if (route && (route->api || route->access == BARE_API_TOKEN)) return bare_error(request, status);
    if (status == BARE_UNAUTHENTICATED) return bare_htmx_redirect(request, "/sign-in");
    int code;
    const char *message;
    switch (status) {
    case BARE_BAD_INPUT: code = 422; message = "Check the submitted values."; break;
    case BARE_FORBIDDEN: code = 403; message = "Access denied."; break;
    case BARE_NOT_FOUND: code = 404; message = "This item is unavailable."; break;
    case BARE_CONFLICT: code = 409; message = "This item already exists, changed, or exceeds a workspace limit."; break;
    case BARE_TOO_LARGE: code = 413; message = "The upload exceeds the size limit."; break;
    case BARE_BUSY: code = 503; message = "Try again shortly."; break;
    default: code = 500; message = "Unable to complete the request."; break;
    }
    const bare_html_field fields[] = {FIELD("message", app_string(message))};
    return full(request, code, BARE_STR("Request failed"), "error", fields, COUNT(fields));
}

static bare_response *workspace_redirect(bare_request *request, bare_str workspace, const char *target)
{
    if (!app_slug(workspace)) return bare_htmx_redirect(request, "/");
    char path[96];
    snprintf(path, sizeof(path), "/workspaces/%.*s/%s", (int)workspace.len, workspace.data, target);
    return bare_htmx_redirect(request, path);
}

bare_response *web_sign_in(bare_request *request)
{
    return full(request, 200, BARE_STR("Sign in"), "sign_in", NULL, 0);
}

bare_response *web_confirm(bare_request *request)
{
    verified_identity identity;
    bare_status status = app_identity_verify(request, &identity);
    if (status != BARE_OK) return web_error(request, status);
    const bare_html_field fields[] = {FIELD("email", identity.email)};
    return full(request, 200, BARE_STR("Confirm sign in"), "confirm", fields, COUNT(fields));
}

bare_response *web_login(bare_request *request)
{
    verified_identity identity;
    bare_status status = app_identity_verify(request, &identity);
    if (status != BARE_OK) return web_error(request, status);
    sign_in_input input;
    status = sign_in_input_bind(request, &input);
    if (status != BARE_OK) return web_error(request, status);
    char token[65], workspace[41];
    app_state *app = bare_request_app_context(request);
    status = app_sign_in(app, request, &identity, input.invitation, token, workspace);
    if (status != BARE_OK) return web_error(request, status);
    bare_response *response = workspace_redirect(request, app_string(workspace), "issues");
    if (bare_response_cookie(response, "bare_session", token, 8 * 60 * 60, app->secure_cookie) != BARE_OK)
        return bare_error(request, BARE_INTERNAL);
    return response;
}

bare_response *web_logout(bare_request *request)
{
    csrf_input input;
    bare_status status = csrf_input_bind(request, &input);
    const actor *identity = bare_request_actor(request);
    if (status != BARE_OK || !app_csrf(identity, input.csrf)) return web_error(request, BARE_FORBIDDEN);
    app_state *app = bare_request_app_context(request);
    status = app_logout(app, request, identity);
    if (status != BARE_OK) return web_error(request, status);
    bare_response *response = bare_htmx_redirect(request, "/sign-in");
    if (bare_response_cookie(response, "bare_session", "", 0, app->secure_cookie) != BARE_OK)
        return bare_error(request, BARE_INTERNAL);
    return response;
}

bare_response *web_account(bare_request *request)
{
    app_state *app = bare_request_app_context(request);
    bare_str link = {0};
    if (app->link_enabled && web_view(request, "link_start", NULL, 0, &link) != BARE_OK)
        return web_error(request, BARE_INTERNAL);
    const bare_html_field fields[] = {MARKUP("link_account", link)};
    return full(request, 200, BARE_STR("Account"), "account", fields, COUNT(fields));
}

bare_response *web_link_confirm(bare_request *request)
{
    verified_identity external;
    bare_status status = app_identity_verify_fresh(request, &external);
    if (status != BARE_OK) return web_error(request, status);
    const actor *identity = bare_request_actor(request);
    const bare_html_field fields[] = {FIELD("email", external.email), FIELD("subject", external.subject),
        FIELD("csrf", app_string(identity->csrf))};
    return full(request, 200, BARE_STR("Link identity"), "link_confirm", fields, COUNT(fields));
}

bare_response *web_link(bare_request *request)
{
    account_link_input input;
    bare_status status = account_link_input_bind(request, &input);
    const actor *identity = bare_request_actor(request);
    if (status != BARE_OK || !app_csrf(identity, input.csrf)) return web_error(request, BARE_FORBIDDEN);
    verified_identity external;
    status = app_identity_verify_fresh(request, &external);
    if (status != BARE_OK) return web_error(request, status);
    if (external.subject.len != input.subject.len || memcmp(external.subject.data, input.subject.data, input.subject.len))
        return web_error(request, BARE_CONFLICT);
    app_state *app = bare_request_app_context(request);
    char token[65];
    status = app_link_account(app, request, identity, &external, token);
    if (status != BARE_OK) return web_error(request, status);
    bare_response *response = bare_htmx_redirect(request, "/account");
    return bare_response_cookie(response, "bare_session", token, 8 * 60 * 60, app->secure_cookie) == BARE_OK ?
        response : bare_error(request, BARE_INTERNAL);
}

typedef struct {
    bare_request *request;
    char *data;
    size_t length, capacity;
} markup;

static bare_status add_markup(markup *rendered, const char *name, const bare_html_field *fields,
                              size_t count)
{
    bare_str content;
    bare_status status = web_view(rendered->request, name, fields, count, &content);
    if (status != BARE_OK) return status;
    if (content.len > rendered->capacity - rendered->length) return BARE_TOO_LARGE;
    memcpy(rendered->data + rendered->length, content.data, content.len);
    rendered->length += content.len;
    return BARE_OK;
}

static bare_status render_workspace(const bare_row *row, void *context)
{
    char slug[41], name[81];
    bare_status status = app_copy_column(row, 0, slug, sizeof(slug));
    if (status == BARE_OK) status = app_copy_column(row, 1, name, sizeof(name));
    if (status != BARE_OK || !app_slug(app_string(slug))) return BARE_INTERNAL;
    const bare_html_field fields[] = {FIELD("workspace", app_string(slug)), FIELD("name", app_string(name))};
    return add_markup(context, "workspace_link", fields, COUNT(fields));
}

static bare_status workspaces_tx(bare_tx *tx, void *context)
{
    markup *rendered = context;
    const actor *identity = bare_request_actor(rendered->request);
    const bare_value values[] = {bare_i64(identity->user_id)};
    return bare_tx_query(tx, "SELECT w.slug,w.name FROM memberships m JOIN workspaces w"
        " ON w.slug=m.workspace WHERE m.user_id=?1 ORDER BY w.slug LIMIT 100",
        values, 1, render_workspace, rendered);
}

bare_response *web_home(bare_request *request)
{
    app_state *app = bare_request_app_context(request);
    markup rendered = {request, bare_request_alloc(request, 65536), 0, 65536};
    if (!rendered.data) return web_error(request, BARE_INTERNAL);
    bare_status status = bare_db_read(app->db, request, workspaces_tx, &rendered);
    if (status != BARE_OK) return web_error(request, status);
    bare_str title = app_string(app_translate(app->default_locale, "workspaces"));
    const bare_html_field fields[] = {FIELD("title", title),
        MARKUP("items", ((bare_str){rendered.data, rendered.length}))};
    return full(request, 200, title, "home", fields, COUNT(fields));
}

static bare_str issue_search_query(bare_str query, char output[244])
{
    size_t length = 0;
    if (query.len) {
        memcpy(output, "&q=", 3);
        length = 3;
    }
    static const char digits[] = "0123456789ABCDEF";
    for (size_t i = 0; i < query.len; ++i) {
        unsigned char byte = (unsigned char)query.data[i];
        output[length++] = '%';
        output[length++] = digits[byte >> 4];
        output[length++] = digits[byte & 15];
    }
    return (bare_str){output, length};
}

bare_response *web_list(bare_request *request)
{
    issue_list_input input;
    bare_status status = issue_list_input_bind(request, &input);
    if (status != BARE_OK) return web_error(request, status);
    app_state *app = bare_request_app_context(request);
    const actor *identity = bare_request_actor(request);
    issue_record issues[50];
    size_t count;
    bool search_enabled = false;
    status = issues_list_visible(app, request, identity, &input, issues, COUNT(issues), &count, &search_enabled);
    if (status != BARE_OK) return web_error(request, status);
    markup rendered = {request, bare_request_alloc(request, 65536), 0, 65536};
    if (!rendered.data) return web_error(request, BARE_INTERNAL);
    for (size_t i = 0; i < count; ++i) {
        issue_output *issue = &issues[i].value;
        const bare_html_field link[] = {FIELD("workspace", issue->workspace_id), FIELD("issue", issue->issue_id),
            FIELD("title", issue->title), FIELD("status", issue->status)};
        status = add_markup(&rendered, "issue_link", link, COUNT(link));
        if (status != BARE_OK) return web_error(request, status);
    }
    bare_str next = {0};
    size_t limit = input.has_limit ? (size_t)input.limit : COUNT(issues);
    if (count && count == limit) {
        char limit_text[24];
        char search_query[244];
        snprintf(limit_text, sizeof(limit_text), "%zu", limit);
        const char *filter = !input.has_status ? "" : app_equals(input.status, "open") ?
            "&status=open" : "&status=draft";
        const bare_html_field fields[] = {FIELD("workspace", input.workspace_id),
            FIELD("after", issues[count - 1].value.issue_id), FIELD("limit", app_string(limit_text)),
            FIELD("status_query", app_string(filter)),
            FIELD("search_query", issue_search_query(input.q, search_query)),
            FIELD("sort_query", app_string(app_equals(input.sort, "-slug") ? "&sort=-slug" : ""))};
        status = web_view(request, "next_page", fields, COUNT(fields), &next);
        if (status != BARE_OK) return web_error(request, status);
    }
    bare_str title = app_string(app_translate(app->default_locale, "issues"));
    bare_str file_nav = {0};
    if (app_files_enabled(app)) {
        const bare_html_field fields[] = {FIELD("workspace", input.workspace_id)};
        status = web_view(request, "file_nav", fields, COUNT(fields), &file_nav);
        if (status != BARE_OK) return web_error(request, status);
    }
    bare_str search = {0};
    if (search_enabled) {
        const bare_html_field fields[] = {FIELD("workspace", input.workspace_id), FIELD("search", input.q)};
        status = web_view(request, "issue_search", fields, COUNT(fields), &search);
        if (status != BARE_OK) return web_error(request, status);
    }
    const bare_html_field fields[] = {FIELD("heading", title), FIELD("workspace", input.workspace_id),
        MARKUP("search_form", search),
        FIELD("csrf", app_string(identity->csrf)), MARKUP("items", ((bare_str){rendered.data, rendered.length})),
        MARKUP("next_page", next), MARKUP("file_nav", file_nav)};
    return full(request, 200, title, "list", fields, COUNT(fields));
}

typedef struct { const actor *actor; bare_str workspace; workspace_role role; } role_query;

static bare_status role_tx(bare_tx *tx, void *context)
{
    role_query *query = context;
    return app_membership(tx, query->actor, query->workspace, &query->role);
}

static bare_response *render_issue(bare_request *request, issue_record *issue, int code, const char *error)
{
    const actor *identity = bare_request_actor(request);
    app_state *app = bare_request_app_context(request);
    role_query query = {identity, issue->value.workspace_id, ROLE_NONE};
    bare_status status = bare_db_read(app->db, request, role_tx, &query);
    if (status != BARE_OK) return web_error(request, status);
    bare_str editor = {0};
    issue_policy policy = {.actor = *identity, .workspace = issue->value.workspace_id,
                           .role = query.role, .action = ISSUE_WRITE};
    if (issues_policy(&policy, issue)) {
        const bare_html_field fields[] = {FIELD("workspace", issue->value.workspace_id),
            FIELD("issue", issue->value.issue_id), FIELD("csrf", app_string(identity->csrf)),
            FIELD("title", issue->value.title), FIELD("revision", app_string(issue->revision))};
        status = web_view(request, "edit_fields", fields, COUNT(fields), &editor);
        if (status != BARE_OK) return web_error(request, status);
    }
    const bare_html_field fields[] = {FIELD("title", issue->value.title), FIELD("status", issue->value.status),
        FIELD("visibility", app_string(issue->value.private ? "Private" : "Workspace")),
        FIELD("error", app_string(error)), MARKUP("editor", editor)};
    if (!bare_htmx_fragment(request)) return full(request, code, issue->value.title, "issue_form", fields, COUNT(fields));
    bare_response *response = bare_html(request, code, templates(request), "issue_form", fields, COUNT(fields));
    return bare_htmx_vary(response) == BARE_OK ? response : bare_error(request, BARE_INTERNAL);
}

bare_response *web_show(bare_request *request)
{
    issue_show_input input;
    bare_status status = issue_show_input_bind(request, &input);
    issue_record issue;
    if (status == BARE_OK) status = issues_read_visible(bare_request_app_context(request), request,
                                                       bare_request_actor(request), &input, &issue);
    return status == BARE_OK ? render_issue(request, &issue, 200, "") : web_error(request, status);
}

bare_response *web_edit(bare_request *request)
{
    issue_update_input input;
    bare_status status = issue_update_input_bind(request, &input);
    const actor *identity = bare_request_actor(request);
    app_state *app = bare_request_app_context(request);
    issue_record issue;
    if (status == BARE_OK) {
        if (!app_csrf(identity, input.csrf)) return web_error(request, BARE_FORBIDDEN);
        status = issues_update(app, request, identity, &input, &issue, NULL);
    }
    if (status == BARE_OK) {
        if (bare_htmx_fragment(request)) return render_issue(request, &issue, 200, "");
        char path[128];
        snprintf(path, sizeof(path), "/workspaces/%s/issues/%s", issue.workspace, issue.slug);
        return bare_htmx_redirect(request, path);
    }
    if (status == BARE_BAD_INPUT || status == BARE_PRECONDITION_REQUIRED ||
        status == BARE_PRECONDITION_FAILED) {
        issue_show_input show = {bare_request_param(request, "workspace_id"), bare_request_param(request, "issue_id")};
        if (issues_read_visible(app, request, identity, &show, &issue) == BARE_OK)
            return status == BARE_BAD_INPUT ? render_issue(request, &issue, 422, "Enter a title of 1–80 bytes.")
                : render_issue(request, &issue, status == BARE_PRECONDITION_FAILED ? 412 : 428,
                    "This edit was based on an older copy. Review the current title before saving.");
    }
    return web_error(request, status);
}

bare_response *web_create(bare_request *request)
{
    issue_create_input input;
    bare_status status = issue_create_input_bind(request, &input);
    if (status != BARE_OK) return web_error(request, status);
    const actor *identity = bare_request_actor(request);
    if (!app_csrf(identity, input.csrf)) return web_error(request, BARE_FORBIDDEN);
    issue_record issue;
    status = issues_create(bare_request_app_context(request), request, identity, &input, &issue, NULL);
    if (status != BARE_OK) return web_error(request, status);
    char path[128];
    snprintf(path, sizeof(path), "/workspaces/%s/issues/%s", issue.workspace, issue.slug);
    return bare_htmx_redirect(request, path);
}

typedef struct { markup *markup; role_query query; } member_list;

static bare_status member_row(const bare_row *row, void *context)
{
    member_list *list = context;
    char email[255], role[9], user[24];
    bare_status status = app_copy_column(row, 1, email, sizeof(email));
    if (status == BARE_OK) status = app_copy_column(row, 2, role, sizeof(role));
    if (status != BARE_OK) return status;
    int64_t id = bare_row_get(row, 0).i64;
    snprintf(user, sizeof(user), "%lld", (long long)id);
    bare_str actions = {0}, transfer = {0};
    if (list->query.role >= ROLE_ADMIN && id != list->query.actor->user_id && strcmp(role, "owner") &&
        (list->query.role == ROLE_OWNER || !strcmp(role, "member"))) {
        const bare_html_field fields[] = {FIELD("workspace", list->query.workspace),
            FIELD("user", app_string(user)), FIELD("csrf", app_string(list->query.actor->csrf))};
        if (list->query.role == ROLE_OWNER) {
            status = web_view(list->markup->request, "transfer", fields, COUNT(fields), &transfer);
            if (status != BARE_OK) return status;
        }
        const bare_html_field combined[] = {fields[0], fields[1], fields[2], MARKUP("transfer", transfer)};
        status = web_view(list->markup->request, "member_actions", combined, COUNT(combined), &actions);
        if (status != BARE_OK) return status;
    }
    const bare_html_field fields[] = {FIELD("email", app_string(email)), FIELD("role", app_string(role)),
        MARKUP("actions", actions)};
    return add_markup(list->markup, "member", fields, COUNT(fields));
}

static bare_status members_tx(bare_tx *tx, void *context)
{
    member_list *list = context;
    bare_status status = role_tx(tx, &list->query);
    if (status != BARE_OK) return status;
    const bare_value values[] = {bare_text(list->query.workspace)};
    return bare_tx_query(tx, "SELECT u.id,u.email,m.role FROM memberships m JOIN users u ON u.id=m.user_id"
                        " WHERE m.workspace=?1 ORDER BY u.id LIMIT 100", values, 1, member_row, list);
}

bare_response *web_workspace(bare_request *request)
{
    workspace_input input;
    bare_status status = workspace_input_bind(request, &input);
    if (status != BARE_OK) return web_error(request, status);
    app_state *app = bare_request_app_context(request);
    const actor *identity = bare_request_actor(request);
    markup rendered = {request, bare_request_alloc(request, 131072), 0, 131072};
    if (!rendered.data) return web_error(request, BARE_INTERNAL);
    member_list list = {&rendered, {identity, input.workspace_id, ROLE_NONE}};
    status = bare_db_read(app->db, request, members_tx, &list);
    if (status != BARE_OK) return web_error(request, status);
    bare_str form = {0};
    if (list.query.role >= ROLE_ADMIN) {
        const bare_html_field fields[] = {FIELD("workspace", input.workspace_id),
            FIELD("csrf", app_string(identity->csrf))};
        status = web_view(request, "invite_form", fields, COUNT(fields), &form);
        if (status != BARE_OK) return web_error(request, status);
    }
    const bare_html_field fields[] = {FIELD("workspace", input.workspace_id),
        MARKUP("items", ((bare_str){rendered.data, rendered.length})), MARKUP("invite_form", form)};
    return full(request, 200, BARE_STR("Workspace settings"), "workspace", fields, COUNT(fields));
}

bare_response *web_invite(bare_request *request)
{
    invite_input input;
    bare_status status = invite_input_bind(request, &input);
    if (status != BARE_OK) return web_error(request, status);
    const actor *identity = bare_request_actor(request);
    if (!app_csrf(identity, input.csrf)) return web_error(request, BARE_FORBIDDEN);
    char token[65];
    status = app_invite(bare_request_app_context(request), request, identity, input.workspace_id,
                        input.email, input.role, token);
    if (status != BARE_OK) return web_error(request, status);
    const app_state *app = bare_request_app_context(request);
    bare_str delivery = app->invite_keys.active.version.len ? BARE_STR("Delivery is queued. You can also share the code below.")
                                        : BARE_STR("Share the code below with the person you invited.");
    const bare_html_field fields[] = {FIELD("email", input.email), FIELD("token", app_string(token)),
        FIELD("delivery", delivery)};
    return full(request, 200, BARE_STR("Invitation created"), "invite_created", fields, COUNT(fields));
}

static bare_response *change_member(bare_request *request, bool transfer)
{
    member_input input;
    bare_status status = member_input_bind(request, &input);
    if (status != BARE_OK) return web_error(request, status);
    const actor *identity = bare_request_actor(request);
    if (!app_csrf(identity, input.csrf)) return web_error(request, BARE_FORBIDDEN);
    status = app_change_member(bare_request_app_context(request), request, identity,
                               input.workspace_id, input.user_id, transfer);
    return status == BARE_OK ? workspace_redirect(request, input.workspace_id, "settings")
                             : web_error(request, status);
}

bare_response *web_remove(bare_request *request) { return change_member(request, false); }
bare_response *web_transfer(bare_request *request) { return change_member(request, true); }

static bare_response *asset(bare_request *request, const char *type, bare_str content)
{
    bare_response *response = bare_reply(request, 200, type, content);
    if (bare_response_header(response, "Cache-Control", "public, max-age=300") != BARE_OK)
        return bare_error(request, BARE_INTERNAL);
    return response;
}

bare_response *web_css(bare_request *request)
{
#ifdef BARE_DEV
    return bare_reply(request, 200, "text/css", app_dev_css(request));
#else
    return asset(request, "text/css", app_css);
#endif
}
bare_response *web_htmx(bare_request *request) { return asset(request, "text/javascript", app_htmx); }
