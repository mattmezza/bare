#include "app.h"
#include "embedded.h"
#include "bare_drivers.h"
#include "bare_websocket.h"
#include "data_jobs.h"
#include "workspace_controls.h"

#include <errno.h>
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

static const char *environment(const char *name, const char *fallback)
{
    const char *value = getenv(name);
    return value && *value ? value : fallback;
}

static bool database_cache_kib(unsigned *cache_kib)
{
    const char *value = environment("BARE_DB_CACHE_KIB", "512");
    if (strspn(value, "0123456789") != strlen(value)) return false;
    unsigned long kib = strtoul(value, NULL, 10);
    if (kib > 65536) return false;
    *cache_kib = (unsigned)kib;
    return true;
}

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
        "deadline expired", "cancelled", "I/O failure", "invalid configuration or statement", "internal error"};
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
    const char *curl = bare_curl_version();
    printf("{\"bare\":\"%s\",\"libevent\":\"%s\",\"sqlite\":\"%s\","
           "\"yyjson\":\"%s\",\"openssl\":\"%s\",\"wslay\":\"%s\",\"html\":%s,\"htmx\":%s,\"tailwind\":%s,"
           "\"sqlite_fts5\":true,\"multipart\":true,"
           "\"tls\":%s,\"smtp\":%s,\"s3\":%s,\"webhook_https\":%s,\"libcurl\":%s%s%s,\"broker_oidc\":%s,"
           "\"test_provider\":%s,\"dev_reload\":%s}\n",
           BARE_VERSION, bare_http_version(), bare_db_version(), bare_json_version(),
           OpenSSL_version(OPENSSL_VERSION), bare_websocket_version(),
#ifdef BARE_API_ONLY
           "false", "null", "null",
#else
           "true", "\"4.0.2\"", "\"4.1.18\"",
#endif
           bare_http_tls_enabled() ? "true" : "false",
           curl ? "true" : "false", curl ? "true" : "false", curl ? "true" : "false",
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

static bare_status serve(app_state *state, const bare_app *app, sigset_t *signals)
{
    bool pending = false;
    bare_status status = bare_db_migrate(state->db, app_migrations, app_migration_count,
                                         BARE_MIGRATE_STATUS, pending_migration, &pending);
    if (status != BARE_OK || pending) return status == BARE_OK ? BARE_CONFLICT : status;
    const char *listen = environment("BARE_LISTEN", "127.0.0.1:8080");
    const char *host = environment("BARE_HOST", NULL);
    const char *origin = environment("BARE_ORIGIN", NULL);
    const char *certificate = environment("BARE_TLS_CERT", NULL);
    const char *private_key = environment("BARE_TLS_KEY", NULL);
    bool standalone = !strcmp(environment("BARE_STANDALONE", "0"), "1");
    if ((standalone && (!host || !origin)) ||
        (!state->secure_cookie && (strncmp(listen, "127.", 4) || standalone))) return BARE_INVALID;
#ifdef BARE_TESTING
    if (standalone || strncmp(listen, "127.", 4)) return BARE_INVALID;
#endif
#ifdef BARE_DEV
    if (standalone || certificate || strncmp(listen, "127.", 4) || !state->dev_directory || !state->dev_secret ||
        strlen(state->dev_secret) != 64) return BARE_INVALID;
#endif
    const char *file_directory = environment("BARE_FILE_DIR", NULL);
    const char *upload_directory = environment("BARE_UPLOAD_DIR", file_directory);
    if (file_directory) {
        status = bare_local_blobs_open(file_directory, APP_UPLOAD_LIMIT, &state->files);
        if (status != BARE_OK) return status;
    }
    bare_server_options options = {.listen_address = listen, .host = host, .origin = origin,
        .workers = SERVER_WORKERS,
        .tls_certificate = certificate, .tls_private_key = private_key,
        .exposure = standalone ? BARE_STANDALONE : BARE_LOOPBACK_ONLY,
        .log_requests = strcmp(environment("BARE_LOG_REQUESTS", "1"), "0") != 0,
        .trace_capacity = state->admin_enabled ? 128 : 0,
        .upload_directory = state->files ? upload_directory : NULL, .upload_bytes = APP_UPLOAD_LIMIT + 8192};
    bare_server *server;
    status = bare_server_start(app, &options, &server);
    if (status != BARE_OK) {
        bare_local_blobs_close(state->files);
        state->files = NULL;
        return status;
    }
    printf("listening %s://%s\n", certificate ? "https" : "http", bare_server_address(server));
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
    if (status == BARE_OK) {
        bare_local_blobs_close(state->files);
        state->files = NULL;
    }
    return status;
}

static bare_status operate(app_state *state, const bare_app *app, int argc, char **argv, sigset_t *signals)
{
    if (argc == 1 || (argc == 2 && !strcmp(argv[1], "serve"))) return serve(state, app, signals);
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
    if (!strcmp(argv[1], "quotas") || !strcmp(argv[1], "flags"))
        return app_workspace_controls(state, argc, argv);
    const char *export_directory = environment("BARE_EXPORT_DIR", "exports");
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
    if ((argc == 2 || (argc == 3 && !strcmp(argv[2], "--once"))) && !strcmp(argv[1], "worker")) {
        const char *directory = environment("BARE_MAIL_DIR", "mail");
        do {
            bare_status status = app_worker_once(state, directory, export_directory);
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
    app_state state = {.clock = {bare_clock_system, NULL},
        .broker_key = environment("BARE_BROKER_KEY", NULL), .issuer = environment("BARE_OIDC_ISSUER", NULL),
        .metrics_key = environment("BARE_METRICS_KEY", NULL),
        .default_locale = environment("BARE_LOCALE", "en"),
#ifndef BARE_API_ONLY
        .admin_enabled = !strcmp(environment("BARE_ADMIN", "0"), "1"),
        .link_enabled = !strcmp(environment("BARE_ACCOUNT_LINK", "0"), "1"),
#endif
#ifdef BARE_DEV
        .dev_directory = environment("BARE_DEV_ROOT", NULL),
        .dev_secret = environment("BARE_RELOAD_SECRET", NULL),
#endif
        .secure_cookie = strcmp(environment("BARE_INSECURE_LOOPBACK", "0"), "1") != 0};
    bare_app app = app_routes(&state);
    if (argc >= 2 && (!strcmp(argv[1], "openapi") || !strcmp(argv[1], "explain")))
        return describe(&app, argc, argv) != BARE_OK;
    if (argc == 2 && !strcmp(argv[1], "check")) return bare_app_check(&app) != BARE_OK;
    char metrics_digest[65];
    if ((state.metrics_key && !app_digest(app_string(state.metrics_key), metrics_digest)) ||
        (state.broker_key && strlen(state.broker_key) < 32) ||
        (state.broker_key == NULL) != (state.issuer == NULL) ||
        (strcmp(state.default_locale, "en") && strcmp(state.default_locale, "de"))) {
        fputs("Invalid broker key, metrics key, issuer or locale.\n", stderr);
        return 2;
    }
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGTERM);
    sigaddset(&signals, SIGINT);
    pthread_sigmask(SIG_BLOCK, &signals, NULL);
    umask(0077);
    bool serving = argc == 1 || (argc == 2 && !strcmp(argv[1], "serve"));
    bare_db_options db = {.path = environment("BARE_DB", "bare.db"),
                          .connections = serving ? SERVER_WORKERS : 1};
    if (!database_cache_kib(&db.cache_kib)) {
        fputs("BARE_DB_CACHE_KIB must be an integer from 0 to 65536.\n", stderr);
        return 2;
    }
    const bare_curl_endpoint webhook = {.endpoint = environment("BARE_WEBHOOK_URL", NULL),
        .ca_file = environment("BARE_WEBHOOK_CA", NULL), .timeout_ms = 5000};
    state.webhook_key = app_string(environment("BARE_WEBHOOK_SECRET", NULL));
    bool network = false;
    if (webhook.endpoint || state.webhook_key.len) {
        if (!webhook.endpoint || state.webhook_key.len < 32 || state.webhook_key.len > 128 ||
            bare_curl_init() != BARE_OK) {
            fputs("Configure the network profile, an HTTPS webhook URL and a 32–128 byte signing key.\n", stderr);
            return 2;
        }
        network = true;
        if (bare_curl_webhook(&webhook, &state.webhooks) != BARE_OK) {
            bare_curl_cleanup();
            fputs("Invalid HTTPS webhook endpoint.\n", stderr);
            return 2;
        }
    }
    bare_status status = bare_db_open(&db, &state.db);
    if (status == BARE_OK) {
        status = operate(&state, &app, argc, argv, &signals);
        bare_status closed = bare_db_close(state.db);
        if (status == BARE_OK) status = closed;
    }
    if (network) bare_curl_cleanup();
    if (status != BARE_OK) {
        fprintf(stderr, "app %s: %s\n", argc > 1 ? argv[1] : "serve", status_name(status));
        if (status == BARE_INVALID)
            fputs("Commands: serve, check, version --json, openapi, explain route METHOD PATH --json,\n"
                  "  migrate status|plan|apply, backup DESTINATION, checkpoint, worker [--once], jobs,\n"
                  "  bootstrap SLUG NAME ISSUER SUBJECT EMAIL, invite WORKSPACE EMAIL ROLE, token WORKSPACE USER_ID\n"
                  "  tokens list WORKSPACE USER_ID, tokens revoke WORKSPACE USER_ID TOKEN_ID\n"
                  "  quotas show WORKSPACE, quotas set WORKSPACE ISSUES FILES FILE_BYTES\n"
                  "  flags set FLAG BASIS_POINTS, flags override FLAG WORKSPACE on|off|inherit, flags check FLAG WORKSPACE\n"
                  "  export request WORKSPACE OWNER_ID, export status|read EXPORT_ID OWNER_ID, retention enqueue\n"
                  "  admin grant|revoke USER_ID (HTML profile)\n",
                  stderr);
    }
    return status == BARE_OK ? 0 : 1;
}
