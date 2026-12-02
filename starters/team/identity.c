#include "app.h"
#include "audit.h"
#include "invite_mail.h"

#include <openssl/crypto.h>
#include <stdio.h>
#include <string.h>

enum { SESSION_SECONDS = 8 * 60 * 60 };

typedef struct {
    const verified_identity *identity;
    const char *invitation_digest;
    const bare_session_ticket *ticket;
    const char *previous_digest;
    char *workspace;
    int64_t now, user;
} login;

typedef struct {
    char workspace[41], role[9], email[255];
} invitation;

static bare_status read_id(const bare_row *row, void *context)
{
    *(int64_t *)context = bare_row_get(row, 0).i64;
    return BARE_OK;
}

static bare_status read_workspace(const bare_row *row, void *context)
{
    return app_copy_column(row, 0, context, 41);
}

static bare_status read_invitation(const bare_row *row, void *context)
{
    invitation *invite = context;
    bare_status status = app_copy_column(row, 0, invite->workspace, sizeof(invite->workspace));
    if (status == BARE_OK) status = app_copy_column(row, 1, invite->role, sizeof(invite->role));
    if (status == BARE_OK) status = app_copy_column(row, 2, invite->email, sizeof(invite->email));
    return status;
}

static bool valid_identity(const verified_identity *identity)
{
    return identity && identity->issuer.data && identity->issuer.len && identity->issuer.len <= 255 &&
           identity->subject.data && identity->subject.len && identity->subject.len <= 255 &&
           !memchr(identity->issuer.data, 0, identity->issuer.len) &&
           !memchr(identity->subject.data, 0, identity->subject.len) && app_email(identity->email);
}

static bare_status broker_identity(void *context, bare_request *request, bare_verified_identity *identity)
{
    const app_state *app = context;
    bare_str marker = bare_request_header(request, "X-Bare-Broker");
    bare_str subject = bare_request_header(request, "X-Bare-Subject");
    bare_str email = bare_request_header(request, "X-Bare-Email");
#ifdef BARE_TESTING
    /* The test executable uses real session issuance with a fixture identity. */
    if (app_equals(bare_request_header(request, "X-Test-Identity"), "invitee")) {
        *identity = (verified_identity){.issuer = BARE_STR("https://fixture.invalid"),
            .subject = BARE_STR("invitee"), .email = BARE_STR("invitee@example.test")};
        return BARE_OK;
    }
#endif
    if (!app->broker_key || !app->issuer || !marker.data ||
        marker.len != strlen(app->broker_key) ||
        CRYPTO_memcmp(marker.data, app->broker_key, marker.len)) return BARE_UNAUTHENTICATED;
    *identity = (verified_identity){.issuer = app_string(app->issuer), .subject = subject, .email = email};
    return valid_identity(identity) ? BARE_OK : BARE_UNAUTHENTICATED;
}

bare_status app_identity_verify(bare_request *request, verified_identity *identity)
{
    app_state *app = bare_request_app_context(request);
    const bare_identity_provider provider = app->identity_provider.get ? app->identity_provider :
        (bare_identity_provider){.get = broker_identity, .context = app};
    bare_status status = bare_identity_verify(&provider, request, identity);
    return status == BARE_OK && !valid_identity(identity) ? BARE_UNAUTHENTICATED : status;
}

bare_status app_identity_verify_fresh(bare_request *request, verified_identity *identity)
{
    app_state *app = bare_request_app_context(request);
    if (!app->link_enabled) return BARE_NOT_FOUND;
    int64_t now = app_now(app);
#ifdef BARE_TESTING
    if (app_equals(bare_request_header(request, "X-Test-Identity"), "linked")) {
        *identity = (verified_identity){.issuer = BARE_STR("https://fixture.invalid"),
            .subject = BARE_STR("linked"), .email = BARE_STR("second@example.test"), .authenticated_at = now};
        return BARE_OK;
    }
#endif
    bare_status status = app_identity_verify(request, identity);
    if (status != BARE_OK) return BARE_FORBIDDEN;
    if (!app->identity_provider.get) {
        bare_str token = bare_request_header(request, "X-Bare-Fresh-Identity");
        if (!token.data || token.len <= 7 || memcmp(token.data, "Bearer ", 7)) return BARE_FORBIDDEN;
        status = bare_identity_broker_time((bare_str){token.data + 7, token.len - 7}, identity, now);
    }
    if (status != BARE_OK || identity->authenticated_at <= 0 || identity->authenticated_at > now ||
        now - identity->authenticated_at > 120) return BARE_FORBIDDEN;
    return BARE_OK;
}

static bare_status account_lookup(bare_tx *tx, const verified_identity *identity, int64_t *id)
{
    const bare_value account[] = {bare_text(identity->issuer), bare_text(identity->subject)};
    return bare_tx_query(tx, "SELECT user_id FROM accounts WHERE issuer=?1 AND subject=?2",
                         account, 2, read_id, id);
}

static bare_status add_account(bare_tx *tx, const verified_identity *identity, int64_t *id)
{
    const bare_value email[] = {bare_text(identity->email)};
    bare_status status = bare_tx_query(tx, "INSERT INTO users(email) VALUES(?1) RETURNING id",
                                      email, 1, read_id, id);
    if (status != BARE_OK) return status;
    const bare_value account[] = {bare_text(identity->issuer), bare_text(identity->subject), bare_i64(*id)};
    return bare_tx_exec(tx, "INSERT INTO accounts(issuer,subject,user_id) VALUES(?1,?2,?3)",
                        account, 3, NULL);
}

static bare_status join_invitation(bare_tx *tx, login *pending)
{
    invitation invite = {0};
    const bare_value values[] = {bare_text(app_string(pending->invitation_digest)),
        bare_i64(pending->now), bare_text(pending->identity->email)};
    bare_status status = bare_tx_query(tx,
        "DELETE FROM invitations WHERE digest=?1 AND expires_at>?2 AND email=?3"
        " RETURNING workspace,role,email",
        values, 3, read_invitation, &invite);
    if (status != BARE_OK) return status;
    if (!invite.workspace[0]) return BARE_FORBIDDEN;
    if (!pending->user) status = add_account(tx, pending->identity, &pending->user);
    if (status != BARE_OK) return status;
    const bare_value member[] = {bare_text(app_string(invite.workspace)), bare_i64(pending->user),
                                 bare_text(app_string(invite.role))};
    status = bare_tx_exec(tx,
        "INSERT INTO memberships(workspace,user_id,role) VALUES(?1,?2,?3)"
        " ON CONFLICT(workspace,user_id) DO NOTHING", member, 3, NULL);
    if (status == BARE_OK) {
        memcpy(pending->workspace, invite.workspace, sizeof(invite.workspace));
        status = app_audit_id(tx, pending->now, pending->user, app_string(invite.workspace),
                              AUDIT_INVITATION_ACCEPTED, pending->user);
    }
    return status;
}

static bare_status sign_in_tx(bare_tx *tx, void *context)
{
    login *pending = context;
    bare_status status = account_lookup(tx, pending->identity, &pending->user);
    if (status != BARE_OK) return status;
    if (pending->invitation_digest) {
        status = join_invitation(tx, pending);
        if (status != BARE_OK) return status;
    } else {
        if (!pending->user) return BARE_FORBIDDEN;
        const bare_value user[] = {bare_i64(pending->user)};
        status = bare_tx_query(tx, "SELECT workspace FROM memberships WHERE user_id=?1 ORDER BY workspace LIMIT 1",
                               user, 1, read_workspace, pending->workspace);
        if (status != BARE_OK) return status;
    }
    if (pending->previous_digest) {
        status = bare_session_revoke(tx, app_string(pending->previous_digest), pending->user, 0, NULL);
        if (status != BARE_OK) return status;
    }
    return bare_session_create(tx, pending->ticket, pending->user, pending->now + SESSION_SECONDS);
}

bare_status app_sign_in(app_state *app, bare_request *request, const verified_identity *identity,
                        bare_str invitation_token, char token[65], char workspace[41])
{
    workspace[0] = '\0';
    if (!valid_identity(identity) || (app->issuer && !app_equals(identity->issuer, app->issuer)))
        return BARE_UNAUTHENTICATED;
    char invitation_digest[65], previous[65];
    int64_t now = app_now(app);
    token[0] = '\0';
    if (now < 0 || now > INT64_MAX - SESSION_SECONDS) return BARE_INVALID;
    if (invitation_token.len && !app_digest(invitation_token, invitation_digest)) return BARE_BAD_INPUT;
    bare_session_ticket ticket;
    bare_status status = bare_session_prepare(&ticket);
    if (status != BARE_OK) return status;
    bool rotate = request && app_digest(bare_request_cookie(request, "bare_session"), previous);
    login pending = {.identity = identity, .invitation_digest = invitation_token.len ? invitation_digest : NULL,
        .ticket = &ticket, .previous_digest = rotate ? previous : NULL, .workspace = workspace, .now = now};
    status = bare_db_write(app->db, request, sign_in_tx, &pending);
    if (status == BARE_OK) memcpy(token, ticket.token, sizeof(ticket.token));
    else workspace[0] = '\0';
    bare_session_clear(&ticket);
    return status;
}

typedef struct {
    const actor *actor;
    const verified_identity *identity;
    const bare_session_ticket *ticket;
    int64_t now;
} account_link;

static bare_status link_tx(bare_tx *tx, void *context)
{
    account_link *link = context;
    bool removed = false;
    bare_status status = bare_session_revoke(tx, app_string(link->actor->digest), link->actor->user_id,
                                           link->now, &removed);
    if (status != BARE_OK) return status;
    if (!removed) return BARE_UNAUTHENTICATED;
    const bare_value link_values[] = {bare_text(link->identity->issuer),
        bare_text(link->identity->subject), bare_i64(link->actor->user_id)};
    status = bare_tx_exec(tx, "INSERT INTO accounts(issuer,subject,user_id) VALUES(?1,?2,?3)",
                          link_values, 3, NULL);
    if (status == BARE_OK) status = bare_session_create(tx, link->ticket, link->actor->user_id, link->now + SESSION_SECONDS);
    if (status != BARE_OK) return status;
    return app_audit_id(tx, link->now, link->actor->user_id, (bare_str){0}, AUDIT_IDENTITY_LINKED, link->actor->user_id);
}

bare_status app_link_account(app_state *app, bare_request *request, const actor *actor,
                             const verified_identity *identity, char token[65])
{
    int64_t now = app_now(app);
    token[0] = '\0';
    if (!actor || actor->api || !actor->user_id || !valid_identity(identity) ||
        (app->issuer && !app_equals(identity->issuer, app->issuer)) ||
        identity->authenticated_at <= 0 || identity->authenticated_at > now ||
        now - identity->authenticated_at > 120 || now > INT64_MAX - SESSION_SECONDS) return BARE_FORBIDDEN;
    bare_session_ticket ticket;
    bare_status status = bare_session_prepare(&ticket);
    if (status != BARE_OK) return status;
    account_link link = {actor, identity, &ticket, now};
    status = bare_db_write(app->db, request, link_tx, &link);
    if (status == BARE_OK) memcpy(token, ticket.token, sizeof(ticket.token));
    bare_session_clear(&ticket);
    return status;
}

static bare_status logout_tx(bare_tx *tx, void *context)
{
    const actor *identity = context;
    return bare_session_revoke(tx, app_string(identity->digest), identity->user_id, 0, NULL);
}

bare_status app_logout(app_state *app, bare_request *request, const actor *identity)
{
    if (!identity || identity->api) return BARE_FORBIDDEN;
    return bare_db_write(app->db, request, logout_tx, (void *)identity);
}

static bare_status read_role(const bare_row *row, void *context)
{
    workspace_role *role = context;
    bare_str text = bare_row_get(row, 0).bytes;
    if (app_equals(text, "owner")) *role = ROLE_OWNER;
    else if (app_equals(text, "admin")) *role = ROLE_ADMIN;
    else if (app_equals(text, "member")) *role = ROLE_MEMBER;
    return *role == ROLE_NONE ? BARE_INTERNAL : BARE_OK;
}

bare_status app_membership(bare_tx *tx, const actor *identity, bare_str workspace, workspace_role *role)
{
    *role = ROLE_NONE;
    if (!identity || !identity->user_id || !app_slug(workspace) ||
        (identity->api && !app_equals(workspace, identity->workspace))) return BARE_NOT_FOUND;
    const bare_value values[] = {bare_text(workspace), bare_i64(identity->user_id)};
    bare_status status = bare_tx_query(tx, "SELECT role FROM memberships WHERE workspace=?1 AND user_id=?2",
                                      values, 2, read_role, role);
    if (status == BARE_OK && *role == ROLE_NONE) return BARE_NOT_FOUND;
    return status;
}

typedef struct {
    actor *actor;
    bare_str workspace;
    int64_t now;
    bool membership;
    char csrf[BARE_SECRET_BUFFER];
} auth_query;

static bare_status read_actor(const bare_row *row, void *context)
{
    actor *identity = context;
    identity->user_id = bare_row_get(row, 0).i64;
    return app_copy_column(row, 1, identity->workspace, sizeof(identity->workspace));
}

static bare_status authorize_tx(bare_tx *tx, void *context)
{
    auth_query *query = context;
    bare_str digest = app_string(query->actor->digest);
    bare_status status;
    if (query->actor->api) {
        const bare_value values[] = {bare_text(digest), bare_i64(query->now)};
        status = bare_tx_query(tx, "SELECT user_id,workspace FROM api_tokens WHERE digest=?1 AND expires_at>?2",
                               values, 2, read_actor, query->actor);
    } else {
        bare_session_record session;
        status = bare_session_read(tx, digest, query->now, &session);
        if (status == BARE_OK) {
            query->actor->user_id = session.user_id;
            memcpy(query->csrf, session.csrf, sizeof(session.csrf));
        }
    }
    if (status != BARE_OK) return status;
    if (!query->actor->user_id) return BARE_UNAUTHENTICATED;
    if (query->membership) {
        workspace_role role;
        return app_membership(tx, query->actor, query->workspace, &role);
    }
    return BARE_OK;
}

bare_status app_authorize(bare_request *request, bare_access access)
{
    bool api = access == BARE_API_TOKEN;
    bare_str credential = api ? bare_request_header(request, "Authorization") :
                                bare_request_cookie(request, "bare_session");
    if (api) {
        if (credential.len != 71 || memcmp(credential.data, "Bearer ", 7)) return BARE_UNAUTHENTICATED;
        credential = (bare_str){credential.data + 7, credential.len - 7};
    }
    app_state *app = bare_request_app_context(request);
    const bare_route *route = bare_request_route(request);
    if (!app->admin_enabled && route && !strncmp(route->path, "/admin", 6) &&
        (!route->path[6] || route->path[6] == '/')) return BARE_NOT_FOUND;
    if (api && app_equals(bare_request_path(request), "/metrics")) {
        return app->metrics_key && strlen(app->metrics_key) == 64 && CRYPTO_memcmp(credential.data, app->metrics_key, credential.len) == 0
            ? BARE_OK : BARE_UNAUTHENTICATED;
    }
    actor *identity = bare_request_alloc(request, sizeof(*identity));
    if (!identity) return BARE_INTERNAL;
    identity->api = api;
    if (!app_digest(credential, identity->digest)) return BARE_UNAUTHENTICATED;
    auth_query query = {.actor = identity, .workspace = bare_request_param(request, "workspace_id"),
                        .now = app_now(app), .membership = access == BARE_WORKSPACE_MEMBER};
    bare_status status = bare_db_read(app->db, request, authorize_tx, &query);
    if (status == BARE_OK && !api)
        status = bare_request_set_csrf(request, (bare_str){query.csrf, BARE_SECRET_LENGTH});
    if (status == BARE_OK) bare_request_set_actor(request, identity);
    return status;
}

typedef struct { bare_str slug, name; const verified_identity *identity; int64_t now; } bootstrap;

static bare_status bootstrap_tx(bare_tx *tx, void *context)
{
    bootstrap *input = context;
    int64_t user = 0;
    bare_status status = account_lookup(tx, input->identity, &user);
    if (status == BARE_OK && !user) status = add_account(tx, input->identity, &user);
    if (status != BARE_OK) return status;
    const bare_value workspace[] = {bare_text(input->slug), bare_text(input->name)};
    status = bare_tx_exec(tx, "INSERT INTO workspaces(slug,name) VALUES(?1,?2)", workspace, 2, NULL);
    if (status != BARE_OK) return status;
    const bare_value member[] = {bare_text(input->slug), bare_i64(user)};
    status = bare_tx_exec(tx, "INSERT INTO memberships(workspace,user_id,role) VALUES(?1,?2,'owner')", member, 2, NULL);
    return status == BARE_OK ? app_audit_id(tx, input->now, 0, input->slug, AUDIT_WORKSPACE_CREATED, user) : status;
}

bare_status app_bootstrap(app_state *app, bare_str slug, bare_str name, const verified_identity *identity)
{
    if (!app_slug(slug) || !name.data || !name.len || name.len > 80 || !valid_identity(identity))
        return BARE_BAD_INPUT;
    bootstrap input = {slug, name, identity, app_now(app)};
    return bare_db_write(app->db, NULL, bootstrap_tx, &input);
}

typedef struct {
    const actor *actor;
    bare_str workspace, email, role, digest, key_version;
    const char *nonce, *locale;
    bare_trace_context parent;
    int64_t now;
} invite_request;

static bare_status invite_tx(bare_tx *tx, void *context)
{
    invite_request *input = context;
    if (input->actor) {
        workspace_role role;
        bare_status status = app_membership(tx, input->actor, input->workspace, &role);
        if (status != BARE_OK) return status;
        if (role < ROLE_ADMIN || (role != ROLE_OWNER && app_equals(input->role, "admin")))
            return BARE_FORBIDDEN;
    }
    const bare_value values[] = {bare_text(input->digest), bare_text(input->workspace),
        bare_text(input->email), bare_text(input->role), bare_i64(input->now + 86400)};
    bare_status status = bare_tx_exec(tx, "INSERT INTO invitations(digest,workspace,email,role,expires_at) VALUES(?1,?2,?3,?4,?5)",
                                      values, 5, NULL);
    if (status == BARE_OK) status = app_audit(tx, input->now, input->actor ? input->actor->user_id : 0,
                                          input->workspace, AUDIT_INVITATION_CREATED, input->workspace);
    if (status != BARE_OK || !input->nonce) return status;
    char payload[130 + BARE_SECRET_VERSION_LIMIT + 1];
    if (app_equals(input->key_version, "legacy")) {
        snprintf(payload, sizeof(payload), "%s.%.*s", input->nonce, (int)input->digest.len, input->digest.data);
    } else {
        snprintf(payload, sizeof(payload), "%.*s.%s.%.*s", (int)input->key_version.len, input->key_version.data,
                 input->nonce, (int)input->digest.len, input->digest.data);
    }
    return bare_job_enqueue(tx, &(bare_job_input){.kind = BARE_STR(APP_INVITE_MAIL_JOB),
        .payload = app_string(payload), .locale = app_string(input->locale),
        .available_at = input->now, .max_attempts = 8, .parent = input->parent});
}

bare_status app_invite(app_state *app, bare_request *request, const actor *identity,
                       bare_str workspace, bare_str email, bare_str role, char token[65])
{
    if (!app_slug(workspace) || !app_email(email) ||
        (!app_equals(role, "admin") && !app_equals(role, "member"))) return BARE_BAD_INPUT;
    bare_str version = app->invite_keys.active.version;
    bool delivery = version.len != 0;
    if (delivery && !bare_mail_address(email)) return BARE_BAD_INPUT;
    char nonce[65], digest[65];
    bare_status status = app_secret(delivery ? nonce : token);
    if (status == BARE_OK && delivery) status = app_invite_mail_token(app, version, app_string(nonce), token);
    if (status == BARE_OK && !app_digest(app_string(token), digest)) status = BARE_INTERNAL;
    if (status == BARE_OK) {
        invite_request input = {.actor = identity, .workspace = workspace, .email = email, .role = role,
            .digest = app_string(digest), .nonce = delivery ? nonce : NULL, .key_version = version,
            .locale = app->default_locale, .parent = bare_request_trace(request),
            .now = app_now(app)};
        status = bare_db_write(app->db, request, invite_tx, &input);
    }
    if (status != BARE_OK) OPENSSL_cleanse(token, 65);
    return status;
}

typedef struct { bare_str workspace, digest; int64_t user, now; } token_request;

static bare_status token_tx(bare_tx *tx, void *context)
{
    token_request *input = context;
    workspace_role role;
    bare_status status = app_membership(tx, &(actor){.user_id = input->user}, input->workspace, &role);
    if (status != BARE_OK) return status;
    const bare_value values[] = {bare_text(input->digest), bare_i64(input->user),
        bare_text(input->workspace), bare_i64(input->now + 86400)};
    status = bare_tx_exec(tx, "INSERT INTO api_tokens(digest,user_id,workspace,expires_at) VALUES(?1,?2,?3,?4)",
                          values, 4, NULL);
    return status == BARE_OK ? app_audit_id(tx, input->now, 0, input->workspace, AUDIT_TOKEN_ISSUED, input->user) : status;
}

bare_status app_token(app_state *app, bare_str workspace, int64_t user, char token[65])
{
    if (!app_slug(workspace) || user <= 0) return BARE_BAD_INPUT;
    char digest[65];
    if (app_secret(token) != BARE_OK || !app_digest(app_string(token), digest)) return BARE_INTERNAL;
    token_request input = {workspace, app_string(digest), user, app_now(app)};
    bare_status status = bare_db_write(app->db, NULL, token_tx, &input);
    if (status != BARE_OK) OPENSSL_cleanse(token, 65);
    return status;
}

static bool token_id(bare_str id)
{
    if (!id.data || id.len != 64) return false;
    for (size_t i = 0; i < id.len; ++i) {
        char ch = id.data[i];
        if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) return false;
    }
    return true;
}

typedef struct {
    bare_str workspace, id;
    int64_t user, now;
    bare_row_callback observe;
    void *context;
} token_operation;

static bare_status list_tokens(bare_tx *tx, void *argument)
{
    token_operation *operation = argument;
    bare_value values[] = {bare_text(operation->workspace), bare_i64(operation->user),
                           bare_i64(operation->now)};
    return bare_tx_query(tx, "SELECT digest,expires_at FROM api_tokens"
                             " WHERE workspace=?1 AND user_id=?2 AND expires_at>?3"
                             " ORDER BY expires_at,digest",
                         values, 3, operation->observe, operation->context);
}

bare_status app_tokens_list(app_state *app, bare_str workspace, int64_t user,
                            bare_row_callback observe, void *context)
{
    if (!app_slug(workspace) || user <= 0 || !observe) return BARE_BAD_INPUT;
    token_operation operation = {.workspace = workspace, .user = user, .now = app_now(app),
                                 .observe = observe, .context = context};
    return bare_db_read(app->db, NULL, list_tokens, &operation);
}

static bare_status revoke_token(bare_tx *tx, void *argument)
{
    token_operation *operation = argument;
    bare_value values[] = {bare_text(operation->workspace), bare_i64(operation->user),
                           bare_text(operation->id)};
    int64_t deleted = 0;
    bare_status status = bare_tx_exec(tx, "DELETE FROM api_tokens WHERE workspace=?1 AND user_id=?2 AND digest=?3",
                                     values, 3, &deleted);
    if (status != BARE_OK) return status;
    if (!deleted) return BARE_NOT_FOUND;
    return app_audit_id(tx, operation->now, 0, operation->workspace, AUDIT_TOKEN_REVOKED, operation->user);
}

bare_status app_token_revoke(app_state *app, bare_str workspace, int64_t user, bare_str id)
{
    if (!app_slug(workspace) || user <= 0 || !token_id(id)) return BARE_BAD_INPUT;
    token_operation operation = {.workspace = workspace, .user = user, .id = id, .now = app_now(app)};
    return bare_db_write(app->db, NULL, revoke_token, &operation);
}

typedef struct { const actor *actor; bare_str workspace; int64_t member, now; bool transfer; } member_change;

static bare_status member_tx(bare_tx *tx, void *context)
{
    member_change *input = context;
    workspace_role role, member_role;
    bare_status status = app_membership(tx, input->actor, input->workspace, &role);
    if (status != BARE_OK) return status;
    if (role < ROLE_ADMIN || (input->transfer && role != ROLE_OWNER)) return BARE_FORBIDDEN;
    status = app_membership(tx, &(actor){.user_id = input->member}, input->workspace, &member_role);
    if (status != BARE_OK) return status;
    if (member_role == ROLE_OWNER || (role == ROLE_ADMIN && member_role != ROLE_MEMBER))
        return BARE_FORBIDDEN;
    const bare_value values[] = {bare_text(input->workspace), bare_i64(input->member),
                                 bare_i64(input->actor->user_id)};
    if (!input->transfer) {
        status = bare_tx_exec(tx, "DELETE FROM api_tokens WHERE workspace=?1 AND user_id=?2",
                            values, 2, NULL);
        if (status != BARE_OK) return status;
        status = bare_tx_exec(tx, "DELETE FROM memberships WHERE workspace=?1 AND user_id=?2", values, 2, NULL);
    } else {
        status = bare_tx_exec(tx, "UPDATE memberships SET role='admin' WHERE workspace=?1 AND user_id=?3",
                              values, 3, NULL);
        if (status == BARE_OK)
            status = bare_tx_exec(tx, "UPDATE memberships SET role='owner' WHERE workspace=?1 AND user_id=?2",
                                  values, 2, NULL);
    }
    if (status != BARE_OK) return status;
    return app_audit_id(tx, input->now, input->actor->user_id, input->workspace,
                         input->transfer ? AUDIT_OWNER_TRANSFERRED : AUDIT_MEMBER_REMOVED, input->member);
}

bare_status app_change_member(app_state *app, bare_request *request, const actor *identity,
                              bare_str workspace, int64_t user, bool transfer)
{
    if (!identity || !app_slug(workspace) || user <= 0 || user == identity->user_id) return BARE_BAD_INPUT;
    member_change input = {.actor = identity, .workspace = workspace, .member = user, .now = app_now(app), .transfer = transfer};
    return bare_db_write(app->db, request, member_tx, &input);
}
