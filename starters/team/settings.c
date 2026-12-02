#include "settings.h"
#include "embedded.h"
#include "bare_image.h"

#include <arpa/inet.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *environment(const char *name, const char *fallback)
{
    const char *value = getenv(name);
    return value && *value ? value : fallback;
}

static bool flag(const char *name, bool fallback, bool *out)
{
    const char *value = environment(name, fallback ? "1" : "0");
    *out = !strcmp(value, "1");
    return *out || !strcmp(value, "0");
}

static bool decimal(const char *value, unsigned maximum, unsigned *out)
{
    if (!*value || strspn(value, "0123456789") != strlen(value)) return false;
    errno = 0;
    unsigned long number = strtoul(value, NULL, 10);
    if (errno || number > maximum) return false;
    *out = (unsigned)number;
    return true;
}

static bool authority(const char *value)
{
    size_t length = strcspn(value, ":");
    const char *const chars = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-";
    if (!length || strlen(value) > 250 || strspn(value, chars) != length ||
        value[0] == '.' || value[length - 1] == '.') return false;
    unsigned port;
    return !value[length] || (decimal(value + length + 1, 65535, &port) && port > 0);
}

static bool origin_valid(const char *value)
{
    const char *scheme = !strncmp(value, "https://", 8) ? value + 8 :
                         !strncmp(value, "http://", 7) ? value + 7 : NULL;
    return scheme && authority(scheme);
}

static bool listen_valid(const char *value, bool *loopback)
{
    char address[INET_ADDRSTRLEN];
    size_t length = strcspn(value, ":");
    unsigned port;
    if (!length || length >= sizeof(address) || value[length] != ':' ||
        strlen(value + length + 1) > 5 || !decimal(value + length + 1, 65535, &port)) return false;
    memcpy(address, value, length);
    address[length] = '\0';
    struct in_addr binary;
    if (inet_pton(AF_INET, address, &binary) != 1) return false;
    *loopback = (ntohl(binary.s_addr) >> 24) == 127;
    return true;
}

const char *app_settings_load(app_settings *out)
{
    *out = (app_settings){
        .database = environment("BARE_DB", "bare.db"), .listen = environment("BARE_LISTEN", "127.0.0.1:8080"),
        .host = environment("BARE_HOST", NULL), .origin = environment("BARE_ORIGIN", NULL),
        .broker_key = environment("BARE_BROKER_KEY", NULL), .issuer = environment("BARE_OIDC_ISSUER", NULL),
        .metrics_key = environment("BARE_METRICS_KEY", NULL), .locale = environment("BARE_LOCALE", "en"),
        .certificate = environment("BARE_TLS_CERT", NULL), .private_key = environment("BARE_TLS_KEY", NULL),
        .file_directory = environment("BARE_FILE_DIR", NULL),
        .mail_directory = environment("BARE_MAIL_DIR", "mail"), .export_directory = environment("BARE_EXPORT_DIR", "exports"),
        .mail_from = environment("BARE_MAIL_FROM", NULL),
        .invite_active = {.version = app_string(environment("BARE_INVITE_MAIL_KEY_VERSION", "legacy")),
            .material = app_string(environment("BARE_INVITE_MAIL_KEY", NULL))},
        .invite_previous = {.version = app_string(environment("BARE_INVITE_MAIL_PREVIOUS_VERSION", NULL)),
            .material = app_string(environment("BARE_INVITE_MAIL_PREVIOUS_KEY", NULL))},
        .smtp = {.endpoint = environment("BARE_SMTP_ENDPOINT", NULL), .username = environment("BARE_SMTP_USERNAME", NULL),
                 .password = environment("BARE_SMTP_PASSWORD", NULL), .ca_file = environment("BARE_SMTP_CA", NULL)},
        .s3 = {.connection = {.endpoint = environment("BARE_S3_ENDPOINT", NULL), .username = environment("BARE_S3_ACCESS_KEY", NULL),
                             .password = environment("BARE_S3_SECRET_KEY", NULL), .ca_file = environment("BARE_S3_CA", NULL)},
               .region = environment("BARE_S3_REGION", "us-east-1"), .max_bytes = APP_UPLOAD_LIMIT},
        .webhook = {.endpoint = environment("BARE_WEBHOOK_URL", NULL), .ca_file = environment("BARE_WEBHOOK_CA", NULL)},
        .webhook_key = environment("BARE_WEBHOOK_SECRET", NULL),
        .otlp = {.endpoint = environment("BARE_OTEL_TRACES_ENDPOINT", NULL),
                 .service_name = environment("BARE_OTEL_SERVICE_NAME", "bare-team"),
                 .ca_file = environment("BARE_OTEL_CA", NULL),
                 .bearer_token = environment("BARE_OTEL_BEARER_TOKEN", NULL), .capacity = 128},
#ifdef BARE_DEV
        .dev_directory = environment("BARE_DEV_ROOT", NULL), .dev_secret = environment("BARE_RELOAD_SECRET", NULL),
#endif
    };
    out->upload_directory = environment("BARE_UPLOAD_DIR", out->file_directory);
    bool insecure;
    if (!flag("BARE_INSECURE_LOOPBACK", false, &insecure)) return "BARE_INSECURE_LOOPBACK must be 0 or 1";
    out->secure_cookie = !insecure;
    if (!flag("BARE_LOG_REQUESTS", true, &out->log_requests)) return "BARE_LOG_REQUESTS must be 0 or 1";
    const char *level = environment("BARE_LOG_LEVEL", "info");
    out->log_enabled = strcmp(level, "off") != 0;
    if (!strcmp(level, "debug")) out->log_level = BARE_LOG_DEBUG;
    else if (!strcmp(level, "warn")) out->log_level = BARE_LOG_WARN;
    else if (!strcmp(level, "error")) out->log_level = BARE_LOG_ERROR;
    else if (!strcmp(level, "info")) out->log_level = BARE_LOG_INFO;
    else if (out->log_enabled) return "BARE_LOG_LEVEL must be debug, info, warn, error or off";
    if (!flag("BARE_STANDALONE", false, &out->standalone)) return "BARE_STANDALONE must be 0 or 1";
    if (!flag("BARE_ADMIN", false, &out->admin)) return "BARE_ADMIN must be 0 or 1";
    if (!flag("BARE_ACCOUNT_LINK", false, &out->link)) return "BARE_ACCOUNT_LINK must be 0 or 1";
    if (!flag("BARE_SCHEDULE_RETENTION", false, &out->recurring_retention)) return "BARE_SCHEDULE_RETENTION must be 0 or 1";
    if (!decimal(environment("BARE_DB_CACHE_KIB", "512"), 65536, &out->cache_kib))
        return "BARE_DB_CACHE_KIB must be an integer from 0 to 65536";
    if (!decimal(environment("BARE_ACTOR_REQUESTS", "0"), 1000000, &out->actor_requests))
        return "BARE_ACTOR_REQUESTS must be an integer from 0 to 1000000";
    if (!decimal(environment("BARE_ACTOR_WINDOW", "60"), 3600, &out->actor_window) || !out->actor_window)
        return "BARE_ACTOR_WINDOW must be 1–3600 seconds";
    const char *scope = environment("BARE_ACTOR_SCOPE", "account");
    if (!strcmp(scope, "credential")) out->actor_scope = APP_RATE_CREDENTIAL;
    else if (!strcmp(scope, "workspace")) out->actor_scope = APP_RATE_WORKSPACE;
    else if (strcmp(scope, "account")) return "BARE_ACTOR_SCOPE must be account, credential or workspace";
    if (!flag("BARE_ACTOR_SHARED", false, &out->actor_shared)) return "BARE_ACTOR_SHARED must be 0 or 1";
    if (!decimal(environment("BARE_OTEL_SAMPLE", "1000"), 10000, &out->otlp.sample_basis_points))
        return "BARE_OTEL_SAMPLE must be 0–10000 basis points";
    if (strlen(out->otlp.service_name) > 96 ||
        strspn(out->otlp.service_name, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-") !=
        strlen(out->otlp.service_name)) return "BARE_OTEL_SERVICE_NAME must be an ASCII identifier of up to 96 characters";
    if (!flag("BARE_TRUST_TRACEPARENT", false, &out->trusted_traceparent)) return "BARE_TRUST_TRACEPARENT must be 0 or 1";
    if ((out->trusted_traceparent || out->otlp.ca_file || out->otlp.bearer_token) && !out->otlp.endpoint)
        return "Set BARE_OTEL_TRACES_ENDPOINT before configuring trace trust or credentials";
    if (!flag("BARE_ATTACHMENT_REVIEW", false, &out->attachment_review))
        return "BARE_ATTACHMENT_REVIEW must be 0 or 1";
    if (!flag("BARE_ATTACHMENT_THUMBNAILS", false, &out->attachment_thumbnails))
        return "BARE_ATTACHMENT_THUMBNAILS must be 0 or 1";
    if (out->attachment_thumbnails && (!out->attachment_review || !bare_png_version()))
        return "Attachment previews require IMAGES=1 and BARE_ATTACHMENT_REVIEW=1";
    if (strcmp(out->locale, "en") && strcmp(out->locale, "de")) return "BARE_LOCALE must be en or de";
    bool loopback;
    if (!listen_valid(out->listen, &loopback)) return "BARE_LISTEN must be an IPv4 address and port";
    if ((!out->standalone && !loopback) || (insecure && (!loopback || out->standalone)))
        return "BARE_LISTEN and BARE_INSECURE_LOOPBACK must match the exposure profile";
    if (out->host && !authority(out->host)) return "BARE_HOST must be a hostname and optional port";
    if (out->origin && !origin_valid(out->origin)) return "BARE_ORIGIN must be an HTTP(S) origin without a path";
    if ((out->certificate == NULL) != (out->private_key == NULL) || (out->certificate && !bare_http_tls_enabled()))
        return "Direct TLS requires a TLS build and both BARE_TLS_CERT and BARE_TLS_KEY";
    if ((out->issuer == NULL) != (out->broker_key == NULL) || (out->broker_key && strlen(out->broker_key) < 32))
        return "Set BARE_OIDC_ISSUER and a BARE_BROKER_KEY of at least 32 characters together";
    if (out->issuer && (strncmp(out->issuer, "https://", 8) || !out->issuer[8] || strpbrk(out->issuer, "@?#\\\t\r\n ")))
        return "BARE_OIDC_ISSUER must be an HTTPS issuer URL";
    if (out->metrics_key) {
        char digest[65];
        if (!app_digest(app_string(out->metrics_key), digest)) return "BARE_METRICS_KEY must be 64 lowercase hex characters";
    }
    const char *mail = environment("BARE_MAIL_DRIVER", "off");
    if (!strcmp(mail, "capture")) out->mail_mode = MAIL_CAPTURE;
    else if (!strcmp(mail, "smtp")) out->mail_mode = MAIL_SMTP;
    else if (strcmp(mail, "off")) return "BARE_MAIL_DRIVER must be off, capture or smtp";
    if (out->mail_mode != MAIL_OFF) {
        char digest[65];
        if (!bare_mail_address(app_string(out->mail_from)) || !app_digest(out->invite_active.material, digest) || !out->origin)
            return "Invitation mail requires BARE_MAIL_FROM, BARE_ORIGIN and a 64-hex BARE_INVITE_MAIL_KEY";
        bool previous = out->invite_previous.material.data || out->invite_previous.version.data;
        if ((previous && !app_digest(out->invite_previous.material, digest)) ||
            bare_secret_check(&(bare_secret_ring){.active = out->invite_active, .previous = &out->invite_previous,
                                                   .previous_count = previous ? 1 : 0}) != BARE_OK)
            return "Use distinct invitation key versions and configure both previous key variables together";
        if (out->mail_mode == MAIL_SMTP && (!out->smtp.endpoint || !out->smtp.username || !out->smtp.password ||
                                            strncmp(out->origin, "https://", 8)))
            return "SMTP requires its endpoint, username, password and an HTTPS BARE_ORIGIN";
    }
    if ((out->s3.connection.endpoint || out->s3.connection.username || out->s3.connection.password) &&
        (!out->s3.connection.endpoint || !out->s3.connection.username || !out->s3.connection.password || !out->upload_directory))
        return "S3 requires BARE_S3_ENDPOINT, BARE_S3_ACCESS_KEY, BARE_S3_SECRET_KEY and a volume via BARE_UPLOAD_DIR";
    if (out->webhook.endpoint || out->webhook_key) {
        size_t length = app_string(out->webhook_key).len;
        if (!out->webhook.endpoint || length < 32 || length > 128)
            return "A webhook requires BARE_WEBHOOK_URL and a 32–128 byte BARE_WEBHOOK_SECRET";
    }
    return NULL;
}

bool app_settings_exposure_ready(const app_settings *settings)
{
    if (!settings->standalone || (settings->host && settings->origin)) return true;
    fputs("Standalone exposure requires BARE_HOST and BARE_ORIGIN.\n", stderr);
    return false;
}

bare_status app_settings_drivers(const app_settings *settings, app_state *state, bool *network)
{
    *network = settings->otlp.endpoint || settings->webhook.endpoint || settings->s3.connection.endpoint || settings->mail_mode == MAIL_SMTP;
    if (*network && bare_curl_init() != BARE_OK) {
        *network = false;
        fputs("Configured external drivers require the network build profile.\n", stderr);
        return BARE_INVALID;
    }
    if (settings->webhook.endpoint && bare_curl_webhook(&settings->webhook, &state->webhooks) != BARE_OK) {
        fputs("Invalid BARE_WEBHOOK_URL.\n", stderr);
        return BARE_INVALID;
    }
    if (settings->s3.connection.endpoint && bare_curl_s3(&settings->s3, &state->s3) != BARE_OK) {
        fputs("Invalid BARE_S3_ENDPOINT, credentials or region.\n", stderr);
        return BARE_INVALID;
    }
    if (settings->mail_mode == MAIL_SMTP && bare_curl_smtp(&settings->smtp, &state->mail) != BARE_OK) {
        fputs("Invalid BARE_SMTP_ENDPOINT or credentials.\n", stderr);
        return BARE_INVALID;
    }
    return BARE_OK;
}

static bool directory_ready(const char *path)
{
    struct stat info;
    return path && lstat(path, &info) == 0 && S_ISDIR(info.st_mode) && access(path, W_OK | X_OK) == 0;
}

static bool database_writable(const char *path)
{
    char *parent = strdup(path);
    if (!parent) return false;
    char *slash = strrchr(parent, '/');
    if (slash == parent) parent[1] = '\0';
    else if (slash) *slash = '\0';
    struct stat info;
    bool result = directory_ready(slash ? parent : ".") &&
        stat(path, &info) == 0 && S_ISREG(info.st_mode) && access(path, R_OK | W_OK) == 0;
    free(parent);
    return result;
}

static void migration_state(void *context, const char *id, const char *checksum, bool applied)
{
    (void)checksum;
    if (applied) return;
    *(bool *)context = false;
    printf("database pending %s\n", id);
}

typedef struct { char bytes[16]; size_t length; } probe_data;

static bare_status probe_write(void *context, char *out, size_t capacity, size_t *count)
{
    (void)context;
    if (capacity < 4) return BARE_IO;
    memcpy(out, "bare", 4);
    *count = 4;
    return BARE_OK;
}

static bare_status probe_read(void *context, bare_str data)
{
    probe_data *out = context;
    if (data.len > sizeof(out->bytes) - out->length) return BARE_IO;
    memcpy(out->bytes + out->length, data.data, data.len);
    out->length += data.len;
    return BARE_OK;
}

static bool probe_s3(const bare_blob_driver *blobs)
{
    char suffix[65], key[90];
    if (app_secret(suffix) != BARE_OK) return false;
    snprintf(key, sizeof(key), "bare-doctor-%s", suffix);
    bare_str object = app_string(key);
    probe_data data = {0};
    bare_status stored = bare_blob_put(blobs, NULL, object, 4, probe_write, NULL);
    bare_status read = stored == BARE_OK ? bare_blob_get(blobs, NULL, object, probe_read, &data) : stored;
    bare_status removed = bare_blob_remove(blobs, NULL, object);
    return read == BARE_OK && data.length == 4 && !memcmp(data.bytes, "bare", 4) && removed == BARE_OK;
}

bare_status app_doctor(const app_settings *settings, app_state *state, bool probe)
{
    bool exposure = app_settings_exposure_ready(settings);
    bool db = database_writable(settings->database), consistent = true, conflict = false;
    if (db) {
        bare_status status = bare_db_open(&(bare_db_options){.path = settings->database, .connections = 1,
                                                            .cache_kib = settings->cache_kib}, &state->db);
        if (status == BARE_OK) {
            status = bare_db_migrate(state->db, app_migrations, app_migration_count, BARE_MIGRATE_STATUS,
                                     migration_state, &consistent);
            conflict = status == BARE_CONFLICT;
            if (bare_db_close(state->db) != BARE_OK) status = BARE_IO;
            state->db = NULL;
        }
        db = status == BARE_OK && consistent;
    }
    if (db) puts("database ok");
    else if (conflict) puts("database fail • Applied history differs from this build. Check the revision and migration ledger.");
    else puts("database fail • Check the volume and run ./app migrate plan and apply.");
    bool files = (!settings->file_directory || directory_ready(settings->file_directory)) &&
                 (!settings->upload_directory || directory_ready(settings->upload_directory));
    bool capture = (settings->mail_mode != MAIL_CAPTURE && !environment("BARE_MAIL_DIR", NULL)) ||
                   directory_ready(settings->mail_directory);
    bool exports = (!settings->recurring_retention && !environment("BARE_EXPORT_DIR", NULL)) ||
                   directory_ready(settings->export_directory);
    bool tls = !settings->certificate || (access(settings->certificate, R_OK) == 0 && access(settings->private_key, R_OK) == 0);
    if (files && capture && exports) puts("volumes ok");
    if (!files) puts("volumes fail • Check BARE_FILE_DIR and BARE_UPLOAD_DIR.");
    if (!capture) puts("volumes fail • Check BARE_MAIL_DIR.");
    if (!exports) puts("volumes fail • Check BARE_EXPORT_DIR.");
    printf("direct TLS %s\n", !settings->certificate ? "off" : tls ? "configured" : "fail • Check certificate and key permissions.");
    printf("listen %s\norigin %s\n", settings->listen, settings->origin ? settings->origin : "off");
    bool oidc = true;
    if (!settings->issuer && !settings->link) puts("OIDC off");
    else if (!settings->issuer || !settings->host || !settings->origin || strncmp(settings->origin, "https://", 8)) {
        puts("OIDC fail • Configure BARE_OIDC_ISSUER, BARE_BROKER_KEY, BARE_HOST and an HTTPS BARE_ORIGIN.");
        oidc = false;
    } else {
        printf("OIDC callback %s/oauth2/callback\n", settings->origin);
        if (settings->link)
            printf("OIDC linking callback %s/oauth2-link/callback • Verify fresh auth_time with the broker.\n", settings->origin);
    }
    printf("invitation mail %s\n", settings->mail_mode == MAIL_SMTP ? "smtp" : settings->mail_mode == MAIL_CAPTURE ? "capture" : "off");
    printf("workspace storage %s\n", state->s3.put ? "s3" : settings->file_directory ? "local" : "off");
    printf("nightly retention %s\n", settings->recurring_retention ? "configured" : "off");
    printf("HTTPS webhook %s\n", state->webhooks.send ? "configured" : "off");
    bool smtp = !probe || settings->mail_mode != MAIL_SMTP || bare_curl_smtp_check(&settings->smtp) == BARE_OK;
    bool s3 = !probe || !state->s3.put || probe_s3(&state->s3);
    if (probe && settings->mail_mode == MAIL_SMTP) printf("SMTP probe %s\n", smtp ? "ok" : "fail • Check TLS and SMTP credentials.");
    if (probe && state->s3.put) printf("S3 probe %s\n", s3 ? "ok" : "fail • Check TLS, region and write/read/delete permissions for bare-doctor-*.");
    return exposure && db && files && capture && exports && tls && oidc && smtp && s3 ? BARE_OK : BARE_INVALID;
}
