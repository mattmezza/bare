#ifndef APP_H
#define APP_H

#include "bare.h"
#include "bare_db.h"
#include "bare_write.h"
#include "bare_drivers.h"
#include "bare_jobs.h"
#include "bare_log.h"
#include "bare_middleware.h"
#include "bare_identity.h"
#include "bare_session.h"
#include "bare_secrets.h"
#include "bare_webhook.h"
#include "contracts.gen.h"
#ifndef BARE_API_ONLY
#include "bare_html.h"
#endif

typedef struct {
    bare_db *db;
    bare_clock clock;
    bare_layer actor_limit;
    bare_rate_limiter *actor_limiter;
    bare_tracer *tracer;
    bare_logger *logger;
    const char *broker_key, *issuer, *metrics_key;
    const char *default_locale;
    bool secure_cookie;
    bool admin_enabled, link_enabled;
    bool attachment_review, attachment_thumbnails;
    bare_local_blobs *files;
    bare_blob_driver s3;
    int download_directory;
    _Atomic unsigned remote_files_active;
    const char *mail_from, *origin;
    bare_secret_ring invite_keys;
    bare_mail_driver mail;
    bool capture_invitations;
    bare_identity_provider identity_provider; /* Optional trusted host adapter. */
    bare_webhook_driver webhooks;
    bare_str webhook_key;
#ifdef BARE_DEV
    const char *dev_directory, *dev_secret;
#endif
} app_state;

typedef struct {
    int64_t user_id;
    bool api;
    char digest[65], csrf[65], workspace[41];
} actor;

typedef enum { ROLE_NONE, ROLE_MEMBER, ROLE_ADMIN, ROLE_OWNER } workspace_role;
enum { APP_UPLOAD_LIMIT = 8 * 1024 * 1024 };
typedef bare_verified_identity verified_identity;

typedef struct {
    issue_output value;
    int64_t author;
    char workspace[41], slug[41], title[81], status[9], revision[33];
} issue_record;

typedef enum { ISSUE_READ, ISSUE_WRITE, ISSUE_DELETE } issue_action;
typedef struct {
    actor actor;
    bare_str workspace;
    workspace_role role;
    issue_action action;
} issue_policy;

bare_app app_routes(app_state *);
bare_status app_authorize(bare_request *, bare_access);
int64_t app_now(const app_state *);
bare_str app_string(const char *);
bool app_equals(bare_str, const char *);
bool app_slug(bare_str);
bool app_email(bare_str);
bare_status app_copy_column(const bare_row *, unsigned, char *, size_t);
bare_status app_secret(char output[65]);
bool app_digest(bare_str secret, char output[65]);
bool app_csrf(const actor *, bare_str);
const char *app_translate(const char *locale, const char *key);
bare_status app_worker_once(app_state *, const char *mail_directory, const char *export_directory);
bare_status app_jobs_list(bare_tx *, void *);

bare_status app_identity_verify(bare_request *, verified_identity *);
bare_status app_identity_verify_fresh(bare_request *, verified_identity *);
bare_status app_sign_in(app_state *, bare_request *, const verified_identity *, bare_str invitation,
                        char token[65], char workspace[41]);
bare_status app_link_account(app_state *, bare_request *, const actor *,
                             const verified_identity *, char rotated_token[65]);
bare_status app_logout(app_state *, bare_request *, const actor *);
bare_status app_bootstrap(app_state *, bare_str slug, bare_str name, const verified_identity *);
bare_status app_invite(app_state *, bare_request *, const actor *, bare_str workspace,
                       bare_str email, bare_str role, char token[65]);
bare_status app_token(app_state *, bare_str workspace, int64_t user, char token[65]);
/* Operator commands. The list callback receives a digest ID and expiry. */
bare_status app_tokens_list(app_state *, bare_str workspace, int64_t user, bare_row_callback, void *);
bare_status app_token_revoke(app_state *, bare_str workspace, int64_t user, bare_str id);
bare_status app_membership(bare_tx *, const actor *, bare_str workspace, workspace_role *);
bare_status app_change_member(app_state *, bare_request *, const actor *, bare_str workspace,
                              int64_t user, bool transfer);

bool issues_policy(const issue_policy *, const issue_record *);
bare_status issues_read_visible(app_state *, bare_request *, const actor *, const issue_show_input *,
                                issue_record *);
bare_status issues_list_visible(app_state *, bare_request *, const actor *, const issue_list_input *,
                                issue_record *, size_t capacity, size_t *count, bool *search_enabled);
bare_status issues_update(app_state *, bare_request *, const actor *, const issue_update_input *,
                          issue_record *, bare_write_result *);
bare_status issues_create(app_state *, bare_request *, const actor *, const issue_create_input *,
                          issue_record *, bare_write_result *);
bare_status issues_delete(app_state *, bare_request *, const actor *, const issue_show_input *, bare_str revision, bare_write_result *);
bare_response *issues_api_list(bare_request *);
bare_response *issues_api_show(bare_request *);
bare_response *issues_api_create(bare_request *);
bare_response *issues_api_update(bare_request *);
bare_response *issues_api_delete(bare_request *);
bare_response *files_list(bare_request *);
bare_response *files_show(bare_request *);
bare_response *files_create(bare_request *);
bare_response *files_download(bare_request *);
bare_response *files_delete(bare_request *);

#ifndef BARE_API_ONLY
bare_status web_view(bare_request *, const char *, const bare_html_field *, size_t, bare_str *);
bare_response *web_frame(bare_request *, int, bare_str title, bare_str content, const char *layout);
bare_response *web_admin(bare_request *);
bare_response *web_admin_activity(bare_request *);
bare_response *web_admin_jobs(bare_request *);
bare_response *web_admin_schedules(bare_request *);
bare_response *web_admin_audit(bare_request *);
bare_response *web_admin_rollout(bare_request *);
bare_response *web_admin_retry(bare_request *);
bare_status app_admin_operator(app_state *, int64_t user, bool grant);
bare_response *web_error(bare_request *, bare_status);
bare_response *web_home(bare_request *);
bare_response *web_sign_in(bare_request *);
bare_response *web_confirm(bare_request *);
bare_response *web_login(bare_request *);
bare_response *web_logout(bare_request *);
bare_response *web_account(bare_request *);
bare_response *web_link_confirm(bare_request *);
bare_response *web_link(bare_request *);
bare_response *web_list(bare_request *);
bare_response *web_show(bare_request *);
bare_response *web_edit(bare_request *);
bare_response *web_create(bare_request *);
bare_response *web_workspace(bare_request *);
bare_response *web_invite(bare_request *);
bare_response *web_remove(bare_request *);
bare_response *web_transfer(bare_request *);
bare_response *web_css(bare_request *);
bare_response *web_htmx(bare_request *);
bare_response *web_files(bare_request *);
bare_response *web_file_upload(bare_request *);
bare_response *web_file_form(bare_request *);
bare_response *web_file_delete(bare_request *);
#endif
#endif
