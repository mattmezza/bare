#ifndef APP_SETTINGS_H
#define APP_SETTINGS_H

#include "rate.h"

typedef enum { MAIL_OFF, MAIL_CAPTURE, MAIL_SMTP } app_mail_mode;

typedef struct {
    const char *database, *listen, *host, *origin, *issuer, *broker_key, *metrics_key, *locale;
    const char *certificate, *private_key, *file_directory, *upload_directory;
    const char *mail_directory, *export_directory, *mail_from, *webhook_key;
    bare_secret_key invite_active, invite_previous;
    bare_curl_endpoint smtp, webhook;
    bare_s3_options s3;
    bare_otlp_options otlp;
    bare_log_level log_level;
    bool log_enabled;
    bool trusted_traceparent;
    bool attachment_review, attachment_thumbnails;
    unsigned cache_kib;
    unsigned actor_requests, actor_window;
    app_rate_scope actor_scope;
    bool actor_shared;
    app_mail_mode mail_mode;
    bool standalone, secure_cookie, log_requests, admin, link, recurring_retention;
#ifdef BARE_DEV
    const char *dev_directory, *dev_secret;
#endif
} app_settings;

/* Returns an environment variable or invariant name on invalid input. */
const char *app_settings_load(app_settings *);
bool app_settings_exposure_ready(const app_settings *);
bare_status app_settings_drivers(const app_settings *, app_state *, bool *network);
bare_status app_doctor(const app_settings *, app_state *, bool probe);

#endif
