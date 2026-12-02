#include "testkit.h"
#include "embedded.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <openssl/crypto.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define LITERAL(text) {(text), sizeof(text) - 1}

static const verified_identity actors[] = {
    [TEST_OWNER] = {.issuer = LITERAL("https://fixture.invalid"), .subject = LITERAL("owner"), .email = LITERAL("owner@example.test")},
    [TEST_MEMBER] = {.issuer = LITERAL("https://fixture.invalid"), .subject = LITERAL("member"), .email = LITERAL("member@example.test")},
    [TEST_OUTSIDER] = {.issuer = LITERAL("https://fixture.invalid"), .subject = LITERAL("outside"), .email = LITERAL("outside@example.test")},
};
static const int64_t user_ids[] = {[TEST_OWNER] = 1, [TEST_OUTSIDER] = 2, [TEST_MEMBER] = 3};

static int64_t fake_now(void *context)
{
    return *(const int64_t *)context;
}

static bare_status seed_issues(bare_tx *tx, void *unused)
{
    (void)unused;
    return bare_tx_exec(tx, "INSERT INTO issues(workspace,slug,author_id,title,private,status) VALUES"
        " ('acme','private-draft',1,'Owner notes',1,'draft'),"
        " ('acme','public-draft',1,'Welcome',0,'draft'),"
        " ('other','foreign-draft',2,'Other workspace',0,'draft')", NULL, 0, NULL);
}

static bare_status open_seeded(app_state *app, const char *file)
{
    bare_status status = bare_db_open(&(bare_db_options){.path = file}, &app->db);
    if (status != BARE_OK) return status;
    status = bare_db_migrate(app->db, app_migrations, app_migration_count, BARE_MIGRATE_APPLY, NULL, NULL);
    if (status == BARE_OK) status = app_bootstrap(app, BARE_STR("acme"), BARE_STR("Acme"), &actors[TEST_OWNER]);
    if (status == BARE_OK) status = app_bootstrap(app, BARE_STR("other"), BARE_STR("Other"), &actors[TEST_OUTSIDER]);
    char invite[65], token[65], workspace[41];
    if (status == BARE_OK) status = app_invite(app, NULL, NULL, BARE_STR("acme"), actors[TEST_MEMBER].email,
                                               BARE_STR("member"), invite);
    if (status == BARE_OK) status = app_sign_in(app, NULL, &actors[TEST_MEMBER], app_string(invite), token, workspace);
    if (status == BARE_OK) {
        actor member = {.user_id = user_ids[TEST_MEMBER]};
        status = app_digest(app_string(token), member.digest) ? app_logout(app, NULL, &member) : BARE_INTERNAL;
    }
    OPENSSL_cleanse(invite, sizeof(invite));
    OPENSSL_cleanse(token, sizeof(token));
    return status == BARE_OK ? bare_db_write(app->db, NULL, seed_issues, NULL) : status;
}

bare_status app_test_seed_file(const char *path)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return errno == EEXIST ? BARE_CONFLICT : BARE_IO;
    if (close(fd) < 0) {
        unlink(path);
        return BARE_IO;
    }
    app_state app = {.clock = {bare_clock_system, NULL}, .default_locale = "en"};
    bare_status status = open_seeded(&app, path);
    if (app.db && bare_db_close(app.db) != BARE_OK) status = BARE_IO;
    if (status != BARE_OK) unlink(path);
    return status;
}

static bool child_path(char *out, size_t capacity, const char *parent, const char *child)
{
    int bytes = snprintf(out, capacity, "%s/%s", parent, child);
    return bytes > 0 && (size_t)bytes < capacity;
}

bare_status app_test_open(app_test *test, int64_t now)
{
    if (!test || now < 0 || now > INT64_MAX - 86400) return BARE_INVALID;
    *test = (app_test){.now = now};
    const char *temp = getenv("TMPDIR");
    if (!temp || !*temp) temp = "/tmp";
    if (!child_path(test->root, sizeof(test->root), temp, "bare-feature-XXXXXX") || !mkdtemp(test->root)) {
        test->root[0] = 0;
        return BARE_IO;
    }
    if (!child_path(test->database, sizeof(test->database), test->root, "fixture.db") ||
        !child_path(test->inbox, sizeof(test->inbox), test->root, "inbox") || mkdir(test->inbox, 0700)) {
        app_test_close(test);
        return BARE_IO;
    }
    test->app = (app_state){.clock = {fake_now, &test->now}, .default_locale = "de", .secure_cookie = true};
    bare_status status = open_seeded(&test->app, test->database);
    if (status != BARE_OK) {
        app_test_close(test);
        return status;
    }
    test->app.capture_invitations = true;
    test->app.mail_from = "sender@example.test";
    test->app.invite_keys.active = (bare_secret_key){.version = BARE_STR("fixture"),
        .material = BARE_STR("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef")};
    test->app.origin = "https://example.test";
    test->routes = app_routes(&test->app);
    return BARE_OK;
}

void app_test_close(app_test *test)
{
    if (!test) return;
    if (test->app.db) bare_db_close(test->app.db);
    if (*test->database) unlink(test->database);
    if (*test->inbox) {
        DIR *mail = opendir(test->inbox);
        if (mail) {
            struct dirent *entry;
            while ((entry = readdir(mail))) {
                if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, "..")) unlinkat(dirfd(mail), entry->d_name, 0);
            }
            closedir(mail);
        }
        rmdir(test->inbox);
    }
    if (*test->root) rmdir(test->root);
    OPENSSL_cleanse(test->credential, sizeof(test->credential));
    *test = (app_test){0};
}

bare_status app_test_advance(app_test *test, int64_t seconds)
{
    if (!test || seconds < 0 || seconds > INT64_MAX - 86400 - test->now) return BARE_INVALID;
    test->now += seconds;
    return BARE_OK;
}

bare_status app_test_as(app_test *test, app_test_actor actor, app_test_channel channel)
{
    if (!test || !test->app.db || (unsigned)actor > TEST_OUTSIDER || (unsigned)channel > TEST_BROWSER) return BARE_INVALID;
    OPENSSL_cleanse(test->credential, sizeof(test->credential));
    test->channel = channel;
    if (actor == TEST_ANONYMOUS) return BARE_OK;
    char secret[65], workspace[41];
    bare_status status = channel == TEST_API ? app_token(&test->app,
        app_string(actor == TEST_OUTSIDER ? "other" : "acme"), user_ids[actor], secret) :
        app_sign_in(&test->app, NULL, &actors[actor], (bare_str){0}, secret, workspace);
    if (status == BARE_OK)
        snprintf(test->credential, sizeof(test->credential), "%s%s", channel == TEST_API ? "Bearer " : "bare_session=", secret);
    OPENSSL_cleanse(secret, sizeof(secret));
    return status;
}

bare_status app_test_send_with_header(app_test *test, bare_method method, const char *path, bare_str body,
                                       bare_header extra, bare_test_response *out)
{
    if (!test || !test->app.db) return BARE_INVALID;
    bool api = test->channel == TEST_API;
    bare_header headers[3] = {{"Content-Type", api ? "application/json" : "application/x-www-form-urlencoded"}};
    size_t count = 1;
    if (test->credential[0]) headers[count++] = (bare_header){api ? "Authorization" : "Cookie", test->credential};
    if (extra.name) headers[count++] = extra;
    return bare_test_request(&test->routes, &(bare_test_input){.method = method, .target = path, .body = body,
        .headers = headers, .header_count = count}, out);
}

bare_status app_test_send(app_test *test, bare_method method, const char *path, bare_str body, bare_test_response *out)
{
    return app_test_send_with_header(test, method, path, body, (bare_header){0}, out);
}

typedef struct { bare_str kind; bare_job *job; } job_sample;

static bare_status job_row(const bare_row *row, void *context)
{
    bare_job *job = context;
    job->id = bare_row_get(row, 0).i64;
    job->attempt = (unsigned)bare_row_get(row, 4).i64;
    bare_status status = app_copy_column(row, 1, job->kind, sizeof(job->kind));
    if (status == BARE_OK) status = app_copy_column(row, 2, job->locale, sizeof(job->locale));
    bare_str payload = bare_row_get(row, 3).bytes;
    if (payload.len >= sizeof(job->payload)) return BARE_INTERNAL;
    if (payload.len) memcpy(job->payload, payload.data, payload.len);
    job->payload_size = payload.len;
    return status;
}

static bare_status pending_job(bare_tx *tx, void *context)
{
    job_sample *sample = context;
    const bare_value values[] = {bare_text(sample->kind)};
    return bare_tx_query(tx, "SELECT id,kind,locale,payload,attempts FROM bare_jobs WHERE kind=?1 AND state='pending'"
                             " ORDER BY id LIMIT 1", values, 1, job_row, sample->job);
}

bare_status app_test_pending(app_test *test, bare_str kind, bare_job *out)
{
    if (!test || !test->app.db || !out) return BARE_INVALID;
    *out = (bare_job){0};
    job_sample sample = {kind, out};
    bare_status status = bare_db_read(test->app.db, NULL, pending_job, &sample);
    return status == BARE_OK && !out->id ? BARE_NOT_FOUND : status;
}

bare_status app_test_run_job(app_test *test)
{
    return test && test->app.db ? app_worker_once(&test->app, test->inbox, test->inbox) : BARE_INVALID;
}

bare_status app_test_mail(app_test *test, int64_t job_id, char *out, size_t capacity)
{
    if (!test || !test->app.db || job_id <= 0 || !out || capacity < 2) return BARE_INVALID;
    char name[40], path[PATH_MAX];
    snprintf(name, sizeof(name), "job-%" PRId64 ".eml", job_id);
    if (!child_path(path, sizeof(path), test->inbox, name)) return BARE_IO;
    FILE *mail = fopen(path, "rb");
    if (!mail) return errno == ENOENT ? BARE_NOT_FOUND : BARE_IO;
    size_t read = fread(out, 1, capacity - 1, mail);
    int extra = fgetc(mail);
    bare_status status = ferror(mail) ? BARE_IO : extra != EOF ? BARE_TOO_LARGE : BARE_OK;
    fclose(mail);
    out[read] = 0;
    return status;
}
