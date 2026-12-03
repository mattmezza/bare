#include "app.h"
#include "embedded.h"
#include "bare_contract.h"
#include "bare_drivers.h"
#include "bare_image.h"
#include "bare_websocket.h"

#include <openssl/crypto.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static const char *setting(const char *name, const char *fallback)
{
    const char *value = getenv(name);
    return value && *value ? value : fallback;
}

static int print_schema(const bare_app *app, int argc, char **argv)
{
    size_t length = 0;
    char *document = NULL;
    if (argc == 2 && !strcmp(argv[1], "openapi")) document = bare_openapi(app, APP_STARTER, &length);
    if (argc == 6 && !strcmp(argv[1], "explain") && !strcmp(argv[2], "route") && !strcmp(argv[5], "--json")) {
        for (bare_method method = BARE_GET; method <= BARE_OPTIONS; ++method) {
            if (!strcmp(argv[3], bare_method_name(method))) {
                document = bare_explain_route(app, method, argv[4], &length);
                break;
            }
        }
    }
    if (!document) {
        fputs("Route or document unavailable. Use the declared route pattern.\n", stderr);
        return 1;
    }
    puts(document);
    free(document);
    return 0;
}

static const char *json_bool(bool value)
{
    return value ? "true" : "false";
}

static void print_version(void)
{
    printf("{\"bare\":\"%s\",\"starter\":\"%s\",\"libevent\":\"%s\",\"sqlite\":\"%s\","
           "\"yyjson\":\"%s\",\"openssl\":\"%s\",\"wslay\":\"%s\","
           "\"tls\":%s,\"network\":%s,\"images\":%s,\"test_provider\":false,",
           BARE_VERSION, APP_STARTER, bare_http_version(), bare_db_version(),
           bare_json_version(), OpenSSL_version(OPENSSL_VERSION), bare_websocket_version(),
           json_bool(bare_http_tls_enabled()), json_bool(bare_curl_version() != NULL),
           json_bool(bare_png_version() != NULL));
#ifdef APP_HTML
    printf("\"html\":true,\"htmx\":\"4.0.2\",\"tailwind\":\"4.1.18\",\"alpine\":\"%s\",", app_alpine_version);
#else
    printf("\"html\":false,");
#endif
#ifdef BARE_DEV
    puts("\"dev_reload\":true}");
#else
    puts("\"dev_reload\":false}");
#endif
}

static bare_status serve(const bare_app *app, const bare_server_options *options)
{
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGTERM);
    sigaddset(&signals, SIGINT);
    if (pthread_sigmask(SIG_BLOCK, &signals, NULL)) return BARE_IO;

    bare_server *server;
    bare_status status = bare_server_start(app, options, &server);
    if (status != BARE_OK) return status;
    printf("listening %s://%s\n", options->tls_certificate ? "https" : "http", bare_server_address(server));
    fflush(stdout);
    int received;
    int wait_error = sigwait(&signals, &received);
    do {
        status = bare_server_stop(server, 5000);
    } while (status == BARE_DEADLINE);
    if (status != BARE_OK) return status;
    status = bare_server_destroy(server);
    return wait_error ? BARE_IO : status;
}

#ifdef APP_DATABASE
static void migration_line(void *context, const char *id, const char *checksum, bool applied)
{
    if (!applied && context) *(bool *)context = true;
    if (!context) printf("%s\t%s\t%s\n", applied ? "applied" : "pending", id, checksum);
}

static bare_status migrate(bare_db *db, const char *command)
{
    bare_migration_mode mode;
    if (!strcmp(command, "status")) mode = BARE_MIGRATE_STATUS;
    else if (!strcmp(command, "plan")) mode = BARE_MIGRATE_PLAN;
    else if (!strcmp(command, "apply")) mode = BARE_MIGRATE_APPLY;
    else return BARE_INVALID;
    return bare_db_migrate(db, app_migrations, app_migration_count, mode, migration_line, NULL);
}
#endif

static bool valid_runtime(const app_state *state, const bare_server_options *options)
{
    if (options->exposure == BARE_STANDALONE && (!options->host || !options->origin)) {
        fputs("Standalone exposure requires BARE_HOST and BARE_ORIGIN.\n", stderr);
        return false;
    }
#ifdef APP_API_AUTH
    if (!state->api_key || strlen(state->api_key) != 64 || strspn(state->api_key, "0123456789abcdef") != 64) {
        fputs("Set BARE_API_KEY to a 64-character lowercase hexadecimal secret.\n", stderr);
        return false;
    }
#endif
#ifdef BARE_DEV
    if (options->exposure != BARE_LOOPBACK_ONLY || options->tls_certificate ||
        !state->dev_directory || !state->dev_secret || strlen(state->dev_secret) != 64) {
        fputs("Start the development executable through bare dev on loopback.\n", stderr);
        return false;
    }
#endif
    (void)state;
    return true;
}

static bare_status run(app_state *state, const bare_app *app, int argc, char **argv)
{
#ifdef APP_DATABASE
    if (argc == 3 && !strcmp(argv[1], "migrate")) return migrate(state->db, argv[2]);
    if (argc == 3 && !strcmp(argv[1], "backup")) return bare_db_backup(state->db, argv[2]);
#endif
    bool doctor = argc == 2 && !strcmp(argv[1], "doctor");
    if (!doctor && argc != 1 && (argc != 2 || strcmp(argv[1], "serve"))) {
        fputs("Usage: app serve | check | openapi | version --json | doctor"
#ifdef APP_DATABASE
              " | migrate status|plan|apply | backup FILE"
#endif
              "\n", stderr);
        return BARE_INVALID;
    }
    const char *standalone = setting("BARE_STANDALONE", "0");
    if (strcmp(standalone, "0") && strcmp(standalone, "1")) {
        fputs("Set BARE_STANDALONE to 0 or 1.\n", stderr);
        return BARE_INVALID;
    }
    const bare_server_options options = {
        .listen_address = setting("BARE_LISTEN", "127.0.0.1:8080"),
        .host = setting("BARE_HOST", NULL),
        .origin = state->origin,
        .exposure = !strcmp(standalone, "1") ? BARE_STANDALONE : BARE_LOOPBACK_ONLY,
        .tls_certificate = setting("BARE_TLS_CERT", NULL),
        .tls_private_key = setting("BARE_TLS_KEY", NULL),
        .workers = 2,
    };
    if (!valid_runtime(state, &options)) return BARE_INVALID;
#ifdef APP_DATABASE
    bool pending = false;
    bare_status status = bare_db_migrate(state->db, app_migrations, app_migration_count,
                                         BARE_MIGRATE_STATUS, migration_line, &pending);
    if (status != BARE_OK) return status;
    if (pending) {
        fputs("Pending migrations. Run ./build/app migrate apply.\n", stderr);
        return BARE_CONFLICT;
    }
#endif
    if (doctor) {
        puts("Configuration and migration checks passed.");
        return BARE_OK;
    }
    return serve(app, &options);
}

int main(int argc, char **argv)
{
    app_state state = {.origin = setting("BARE_ORIGIN", NULL)};
#ifdef APP_API_AUTH
    state.api_key = setting("BARE_API_KEY", NULL);
#endif
#ifdef BARE_DEV
    state.dev_directory = setting("BARE_DEV_ROOT", NULL);
    state.dev_secret = setting("BARE_RELOAD_SECRET", NULL);
#endif
    const bare_app app = app_routes(&state);
    if (argc == 3 && !strcmp(argv[1], "version") && !strcmp(argv[2], "--json")) {
        print_version();
        return 0;
    }
    if (argc >= 2 && (!strcmp(argv[1], "openapi") || !strcmp(argv[1], "explain")))
        return print_schema(&app, argc, argv);
    bare_status status = bare_app_check(&app);
    if (status == BARE_OK && (argc != 2 || strcmp(argv[1], "check"))) {
        umask(0077);
#ifdef APP_DATABASE
        const bare_db_options database = {.path = setting("BARE_DB", "bare.db"), .connections = 2, .cache_kib = 512};
        status = bare_db_open(&database, &state.db);
#endif
        if (status == BARE_OK) status = run(&state, &app, argc, argv);
        if (state.db) {
            bare_status closed = bare_db_close(state.db);
            if (status == BARE_OK) status = closed;
        }
    }
    if (status != BARE_OK) fprintf(stderr, "app failed (bare status %d).\n", status);
    return status != BARE_OK;
}
