#include "app.h"
#include "attachments.h"
#include "bare_image.h"
#include "storage_jobs.h"
#include "invite_mail.h"
#include "audit.h"
#include "embedded.h"
#include "bare_drivers.h"
#include "bare_websocket.h"
#include "data_jobs.h"
#include "workspace_controls.h"
#include "settings.h"
#include "schedules.h"
#include "mail_templates.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <openssl/crypto.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <unistd.h>

static bool user_id(const char *text, int64_t *user)
{
    if (strspn(text, "0123456789") != strlen(text)) return false;
    errno = 0;
    intmax_t id = strtoimax(text, NULL, 10);
    if (errno || id <= 0 || id > INT64_MAX) return false;
    *user = (int64_t)id;
    return true;
}

static bare_status print_token(const bare_row *row, void *context)
{
    (void)context;
    char id[65];
    bare_status status = app_copy_column(row, 0, id, sizeof(id));
    if (status != BARE_OK) return status;
    return printf("%s\t%" PRId64 "\n", id, bare_row_get(row, 1).i64) < 0 ? BARE_IO : BARE_OK;
}

static const char *status_name(bare_status status)
{
    static const char *const names[] = {"ok", "invalid input", "authentication required", "forbidden",
        "not found", "conflict or migration history mismatch", "limit exceeded", "busy",
        "deadline expired", "cancelled", "I/O failure", "invalid configuration or statement", "internal error", "precondition required", "stale revision"};
    return (unsigned)status < sizeof(names) / sizeof(*names) ? names[status] : "unknown error";
}

static void migration_line(void *context, const char *id, const char *sum, bool applied)
{
    (void)context;
    printf("%s\t%s\t%s\n", applied ? "applied" : "pending", id, sum);
}

static void pending_migration(void *context, const char *id, const char *sum, bool applied)
{
    if (!applied) {
        *(bool *)context = true;
        fprintf(stderr, "Pending migration %s (%s). Run ./app migrate apply.\n", id, sum);
    }
}

static bare_status version(void)
{
    const char *curl = bare_curl_version(), *png = bare_png_version(), *jpeg = bare_jpeg_version();
    printf("{\"libpng\":%s%s%s,\"libjpeg\":%s%s%s,\"attachment_review\":true,\"otel_traces\":%s,",
        png ? "\"" : "", png ? png : "null", png ? "\"" : "",
        jpeg ? "\"" : "", jpeg ? jpeg : "null", jpeg ? "\"" : "",
        curl ? "true" : "false");
    printf("\"bare\":\"%s\",\"libevent\":\"%s\",\"sqlite\":\"%s\","
           "\"yyjson\":\"%s\",\"openssl\":\"%s\",\"wslay\":\"%s\",\"html\":%s,\"htmx\":%s,\"tailwind\":%s,"
           "\"sqlite_fts5\":true,\"multipart\":true,"
           "\"prometheus_metrics\":true,\"structured_logs\":true,"
           "\"audit\":true,\"scheduler\":true,\"email_templates\":true,"
           "\"tls\":%s,\"smtp\":%s,\"smtp_starttls\":%s,\"s3\":%s,\"webhook_https\":%s,\"libcurl\":%s%s%s,\"broker_oidc\":%s,"
           "\"test_provider\":%s,\"dev_reload\":%s}\n",
           BARE_VERSION, bare_http_version(), bare_db_version(), bare_json_version(),
           OpenSSL_version(OPENSSL_VERSION), bare_websocket_version(),
#ifdef BARE_API_ONLY
           "false", "null", "null",
#else
           "true", "\"4.0.2\"", "\"4.1.18\"",
#endif
           bare_http_tls_enabled() ? "true" : "false",
           curl ? "true" : "false", curl ? "true" : "false",
           curl ? "true" : "false", curl ? "true" : "false",
           curl ? "\"" : "", curl ? curl : "null", curl ? "\"" : "",
#ifdef BARE_API_ONLY
           "false",
#else
           "true",
#endif
#ifdef BARE_TESTING
           "true",
#else
           "false",
#endif
#ifdef BARE_DEV
           "true"
#else
           "false"
#endif
    );
    return BARE_OK;
}

static bare_status describe(const bare_app *app, int argc, char **argv)
{
    size_t len = 0;
    char *document = NULL;
    if (argc == 2 && !strcmp(argv[1], "openapi")) document = bare_openapi(app, "bare issues", &len);
    if ((argc == 5 || (argc == 6 && !strcmp(argv[5], "--json"))) &&
        !strcmp(argv[1], "explain") && !strcmp(argv[2], "route")) {
        bare_method method = BARE_GET;
        while (method <= BARE_OPTIONS && strcmp(bare_method_name(method), argv[3])) ++method;
        document = bare_explain_route(app, method, argv[4], &len);
    }
    if (!document) {
        fputs("Route or document unavailable. Pass the registered route pattern and method.\n", stderr);
        return BARE_NOT_FOUND;
    }
    fwrite(document, 1, len, stdout);
    putchar('\n');
    free(document);
    return BARE_OK;
}

enum { SERVER_WORKERS = 4 };

static bare_status serve(app_state *state, const app_settings *settings, sigset_t *signals)
{
    if (!app_settings_exposure_ready(settings)) return BARE_INVALID;
    bool pending = false;
    bare_status status = bare_db_migrate(state->db, app_migrations, app_migration_count,
                                         BARE_MIGRATE_STATUS, pending_migration, &pending);
    if (status != BARE_OK || pending) return status == BARE_OK ? BARE_CONFLICT : status;
#ifdef BARE_TESTING
    if (settings->standalone || strncmp(settings->listen, "127.", 4)) return BARE_INVALID;
#endif
#ifdef BARE_DEV
    if (settings->standalone || settings->certificate || strncmp(settings->listen, "127.", 4) ||
        !state->dev_directory || !state->dev_secret || strlen(state->dev_secret) != 64) return BARE_INVALID;
#endif
    bare_server_options options = {.listen_address = settings->listen, .host = settings->host, .origin = settings->origin,
        .workers = SERVER_WORKERS,
        .tls_certificate = settings->certificate, .tls_private_key = settings->private_key,
        .exposure = settings->standalone ? BARE_STANDALONE : BARE_LOOPBACK_ONLY,
        .log_requests = settings->log_enabled && settings->log_requests, .tracer = state->tracer,
        .logger = state->logger, .measure_requests = settings->metrics_key != NULL,
        .trust_traceparent = settings->trusted_traceparent, .trace_capacity = state->admin_enabled ? 128 : 0,
        .upload_directory = (state->files || state->s3.put) ? settings->upload_directory : NULL,
        .upload_bytes = APP_UPLOAD_LIMIT + 8192};
    bare_rate_limiter *limit;
    status = app_rate_open(state, settings->actor_requests, settings->actor_window,
                           settings->actor_scope, settings->actor_shared, &limit);
    if (status != BARE_OK) goto release_limit;
    const bare_app app = app_routes(state);
    bare_server *server;
    status = bare_server_start(&app, &options, &server);
    if (status != BARE_OK) goto release_limit;
    printf("listening %s://%s\n", settings->certificate ? "https" : "http", bare_server_address(server));
    fflush(stdout);
    int signal;
    sigwait(signals, &signal);
    status = bare_server_stop(server, 5000);
    while (status == BARE_DEADLINE) {
        fputs("Waiting for outstanding requests.\n", stderr);
        status = bare_server_stop(server, 5000);
    }
    if (status != BARE_OK) return status;
    status = bare_server_destroy(server);
    if (status != BARE_OK) return status;
release_limit:
    bare_rate_close(limit);
    state->actor_limiter = NULL;
    return status;
}

static bare_status operate(app_state *state, const app_settings *settings,
                           int argc, char **argv, sigset_t *signals)
{
    if (argc == 1 || (argc == 2 && !strcmp(argv[1], "serve"))) return serve(state, settings, signals);
    if (argc == 3 && !strcmp(argv[1], "migrate")) {
        bare_migration_mode mode;
        if (!strcmp(argv[2], "status")) mode = BARE_MIGRATE_STATUS;
        else if (!strcmp(argv[2], "plan")) mode = BARE_MIGRATE_PLAN;
        else if (!strcmp(argv[2], "apply")) mode = BARE_MIGRATE_APPLY;
        else return BARE_INVALID;
        return bare_db_migrate(state->db, app_migrations, app_migration_count, mode, migration_line, NULL);
    }
    if (argc == 2 && !strcmp(argv[1], "checkpoint")) {
        bare_checkpoint result;
        bare_status status = bare_db_checkpoint(state->db, &result);
        if (status == BARE_OK) printf("{\"frames\":%d,\"checkpointed\":%d,\"elapsed_ms\":%llu}\n",
                                      result.frames, result.checkpointed, (unsigned long long)result.elapsed_ms);
        return status;
    }
    if (argc == 3 && !strcmp(argv[1], "backup")) return bare_db_backup(state->db, argv[2]);
    if (argc == 7 && !strcmp(argv[1], "bootstrap")) {
        const verified_identity identity = {.issuer = app_string(argv[4]), .subject = app_string(argv[5]),
                                             .email = app_string(argv[6])};
        return app_bootstrap(state, app_string(argv[2]), app_string(argv[3]), &identity);
    }
    if (argc == 5 && !strcmp(argv[1], "invite")) {
        char token[65];
        bare_status status = app_invite(state, NULL, NULL, app_string(argv[2]), app_string(argv[3]),
                                        app_string(argv[4]), token);
        if (status == BARE_OK) puts(token);
        return status;
    }
    if (argc == 4 && !strcmp(argv[1], "token")) {
        int64_t user;
        if (!user_id(argv[3], &user)) return BARE_INVALID;
        char token[65];
        bare_status status = app_token(state, app_string(argv[2]), user, token);
        if (status == BARE_OK) puts(token);
        OPENSSL_cleanse(token, sizeof(token));
        return status;
    }
    if ((argc == 5 || argc == 6) && !strcmp(argv[1], "tokens")) {
        int64_t user;
        if (!user_id(argv[4], &user)) return BARE_INVALID;
        if (argc == 5 && !strcmp(argv[2], "list"))
            return app_tokens_list(state, app_string(argv[3]), user, print_token, NULL);
        if (argc == 6 && !strcmp(argv[2], "revoke"))
            return app_token_revoke(state, app_string(argv[3]), user, app_string(argv[5]));
        return BARE_INVALID;
    }
    if (argc == 2 && !strcmp(argv[1], "jobs")) return bare_db_read(state->db, NULL, app_jobs_list, NULL);
    if (argc >= 2 && argc <= 4 && !strcmp(argv[1], "audit")) {
        bare_audit_filter filter = {.limit = 100};
        if (argc >= 3 && strcmp(argv[2], "-")) {
            filter.workspace = app_string(argv[2]);
            if (!app_slug(filter.workspace)) return BARE_INVALID;
        }
        if (argc == 4) filter.action = app_string(argv[3]);
        return bare_db_read(state->db, NULL, app_audit_print, &filter);
    }
    if (!strcmp(argv[1], "attachments")) return app_attachments_command(state, argc, argv);
    if (argc == 3 && !strcmp(argv[1], "secrets") && !strcmp(argv[2], "status"))
        return app_secret_status(state);
    if (!strcmp(argv[1], "quotas") || !strcmp(argv[1], "flags"))
        return app_workspace_controls(state, argc, argv);
    const char *export_directory = settings->export_directory;
    if (!strcmp(argv[1], "export") || !strcmp(argv[1], "retention"))
        return app_data_command(state, export_directory, argc, argv);
#ifndef BARE_API_ONLY
    if (argc == 4 && !strcmp(argv[1], "admin")) {
        bool grant = !strcmp(argv[2], "grant");
        if ((!grant && strcmp(argv[2], "revoke")) ||
            strspn(argv[3], "0123456789") != strlen(argv[3])) return BARE_INVALID;
        return app_admin_operator(state, strtoll(argv[3], NULL, 10), grant);
    }
#endif
    if (argc == 3 && !strcmp(argv[1], "schedule")) {
        if (!strcmp(argv[2], "status")) return bare_db_read(state->db, NULL, app_schedule_status, NULL);
        if (!strcmp(argv[2], "tick") && settings->recurring_retention) {
            size_t enqueued;
            bare_status status = app_schedule_poll(state, &enqueued);
            if (status == BARE_OK) printf("%zu\n", enqueued);
            return status;
        }
        return BARE_INVALID;
    }
    if ((argc == 2 || (argc == 3 && !strcmp(argv[2], "--once"))) && !strcmp(argv[1], "worker")) {
        time_t next_poll = 0;
        do {
            if (settings->recurring_retention) {
                struct timespec monotonic;
                if (clock_gettime(CLOCK_MONOTONIC, &monotonic)) return BARE_IO;
                if (monotonic.tv_sec >= next_poll) {
                    bare_status status = app_schedule_poll(state, NULL);
                    if (status != BARE_OK && status != BARE_BUSY) return status;
                    if (status == BARE_OK) next_poll = monotonic.tv_sec + 10;
                    if (status == BARE_BUSY && argc == 3) return status;
                }
            }
            bare_status status = app_worker_once(state, settings->mail_directory, export_directory);
            if (status != BARE_OK && status != BARE_NOT_FOUND && status != BARE_BUSY) return status;
            if (argc == 3) return BARE_OK;
            struct timespec interval = {.tv_nsec = 200000000};
            if (sigtimedwait(signals, NULL, &interval) >= 0) break;
        } while (true);
        return BARE_OK;
    }
    return BARE_INVALID;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "version")) return version() != BARE_OK;
    app_state state = {.clock = {bare_clock_system, NULL}, .download_directory = -1};
    bare_app app = app_routes(&state);
    if (argc >= 2 && (!strcmp(argv[1], "openapi") || !strcmp(argv[1], "explain")))
        return describe(&app, argc, argv) != BARE_OK;
    if (argc == 2 && !strcmp(argv[1], "check"))
        return bare_app_check(&app) != BARE_OK || app_mail_check() != BARE_OK;
    if (argc >= 2 && !strcmp(argv[1], "mail")) {
        bare_status status = argc == 6 && !strcmp(argv[2], "preview")
            ? app_mail_preview(argv[3], argv[4], argv[5]) : BARE_INVALID;
        if (status == BARE_OK) return 0;
        fprintf(stderr, "Mail preview: %s.\nUsage: app mail preview NAME LOCALE text|html|eml\n", status_name(status));
        return 1;
    }
    app_settings settings;
    const char *invalid = app_settings_load(&settings);
    if (invalid) {
        fprintf(stderr, "%s.\n", invalid);
        return 2;
    }
    state.broker_key = settings.broker_key;
    state.issuer = settings.issuer;
    state.metrics_key = settings.metrics_key;
    state.default_locale = settings.locale;
    state.secure_cookie = settings.secure_cookie;
    state.mail_from = settings.mail_from;
    if (settings.mail_mode != MAIL_OFF)
        state.invite_keys = (bare_secret_ring){.active = settings.invite_active, .previous = &settings.invite_previous,
            .previous_count = settings.invite_previous.material.data ? 1 : 0};
    state.origin = settings.origin;
    state.attachment_review = settings.attachment_review;
    state.attachment_thumbnails = settings.attachment_thumbnails;
    state.capture_invitations = settings.mail_mode == MAIL_CAPTURE;
    state.webhook_key = app_string(settings.webhook_key);
#ifndef BARE_API_ONLY
    state.admin_enabled = settings.admin;
    state.link_enabled = settings.link;
#endif
#ifdef BARE_DEV
    state.dev_directory = settings.dev_directory;
    state.dev_secret = settings.dev_secret;
#endif
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGTERM);
    sigaddset(&signals, SIGINT);
    pthread_sigmask(SIG_BLOCK, &signals, NULL);
    umask(0077);
    bool network;
    bare_status status = app_settings_drivers(&settings, &state, &network);
    bool doctor = (argc == 2 || (argc == 3 && !strcmp(argv[2], "--probe"))) && !strcmp(argv[1], "doctor");
    if (status == BARE_OK && doctor) {
        status = app_doctor(&settings, &state, argc == 3);
    } else if (status == BARE_OK) {
        bool serving = argc == 1 || (argc == 2 && !strcmp(argv[1], "serve"));
        const bare_db_options db = {.path = settings.database, .connections = serving ? SERVER_WORKERS : 1,
                                    .cache_kib = settings.cache_kib};
        status = bare_db_open(&db, &state.db);
        if (status == BARE_OK) {
            bool working = argc >= 2 && !strcmp(argv[1], "worker");
            bool inspecting = argc == 6 && !strcmp(argv[1], "attachments") && !strcmp(argv[2], "inspect");
            if (serving || working || inspecting)
                status = app_storage_open(&state, settings.file_directory, settings.upload_directory);
            if (status == BARE_OK && settings.otlp.endpoint && (serving || working)) {
                status = bare_otlp_open(&settings.otlp, &state.tracer);
                if (status != BARE_OK) fputs("Check the OTLP endpoint, service name and credentials.\n", stderr);
            }
            if (status == BARE_OK && settings.log_enabled && (serving || working))
                status = bare_logger_open(&(bare_logger_options){.service_name = settings.otlp.service_name,
                    .minimum = settings.log_level}, &state.logger);
            if (status == BARE_OK) status = operate(&state, &settings, argc, argv, &signals);
            /* The process is exiting. A blocked stderr sink may finish on its own thread. */
            bare_logger_close(state.logger, 1000);
            if (state.tracer) {
                if (bare_tracer_flush(state.tracer, 2500) == BARE_DEADLINE)
                    fputs("Trace export flush expired. Discarding queued spans.\n", stderr);
                bare_tracer_close(state.tracer);
            }
            app_storage_close(&state);
            bare_status closed = bare_db_close(state.db);
            if (status == BARE_OK) status = closed;
        }
    }
    if (network) bare_curl_cleanup();
    if (doctor) return status == BARE_OK ? 0 : 1;
    if (status != BARE_OK) {
        fprintf(stderr, "app %s: %s\n", argc > 1 ? argv[1] : "serve", status_name(status));
        if (status == BARE_INVALID)
            fputs("Commands: serve, check, doctor [--probe], version --json, openapi, explain route METHOD PATH --json,\n"
                  "  mail preview NAME LOCALE text|html|eml, secrets status\n"
                  "  migrate status|plan|apply, backup DESTINATION, checkpoint, worker [--once], jobs, schedule status|tick, audit [WORKSPACE|- [ACTION]],\n"
                  "  bootstrap SLUG NAME ISSUER SUBJECT EMAIL, invite WORKSPACE EMAIL ROLE, token WORKSPACE USER_ID\n"
                  "  tokens list WORKSPACE USER_ID, tokens revoke WORKSPACE USER_ID TOKEN_ID\n"
                  "  quotas show WORKSPACE, quotas set WORKSPACE ISSUES FILES FILE_BYTES\n"
                  "  flags set FLAG BASIS_POINTS, flags override FLAG WORKSPACE on|off|inherit [SECONDS],\n"
                  "  flags check|explain FLAG WORKSPACE, flags cohort FLAG [LIMIT [AFTER]]\n"
                  "  export request WORKSPACE OWNER_ID, export status|read EXPORT_ID OWNER_ID, retention enqueue\n"
                  "  attachments list WORKSPACE [AFTER], attachments inspect|approve|reject WORKSPACE FILE REVIEW_ID\n"
                  "  admin grant|revoke USER_ID (HTML profile)\n",
                  stderr);
    }
    return status == BARE_OK ? 0 : 1;
}
