#include "app.h"
#include "workspace_controls.h"
#include "embedded.h"
#include "testkit.h"
#include "rate.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int64_t fake_clock(void *context) { return *(int64_t *)context; }

static bare_status scalar(const bare_row *row, void *context)
{
    *(int64_t *)context = bare_row_get(row, 0).i64;
    return BARE_OK;
}

static int64_t number(bare_db *db, const char *sql)
{
    bare_tx *tx;
    assert(bare_tx_begin_read(db, NULL, &tx) == BARE_OK);
    int64_t value = -1;
    assert(bare_tx_query(tx, sql, NULL, 0, scalar, &value) == BARE_OK);
    assert(bare_tx_commit(tx) == BARE_OK);
    return value;
}

static bare_status old_rows(bare_tx *tx, void *context)
{
    const bare_str *digest = context;
    const char *statements[] = {
        "INSERT INTO users(id,email) VALUES(1,'owner@example.test'),(2,'other@example.test')",
        "INSERT INTO accounts VALUES('https://fixture.invalid','owner',1),('https://fixture.invalid','elsewhere',2)",
        "INSERT INTO workspaces VALUES('acme','Acme'),('other','Other')",
        "INSERT INTO memberships VALUES('acme',1,'owner'),('other',2,'owner')",
    };
    for (size_t i = 0; i < sizeof(statements) / sizeof(*statements); ++i) {
        bare_status status = bare_tx_exec(tx, statements[i], NULL, 0, NULL);
        if (status != BARE_OK) return status;
    }
    const bare_value token[] = {bare_text(*digest)};
    bare_status status = bare_tx_exec(tx, "INSERT INTO api_tokens VALUES(?1,1,'acme',87400)", token, 1, NULL);
    if (status != BARE_OK) return status;
    return bare_tx_exec(tx, "INSERT INTO issues(workspace,slug,title,author_id,private,status) VALUES"
        "('acme','legacy','Legacy',1,0,'open'),"
        "('acme','private-draft','Confidential',1,1,'draft'),"
        "('acme','public-draft','Public',1,0,'draft'),"
        "('other','foreign-draft','Foreign Confidential',2,0,'draft')", NULL, 0, NULL);
}

static bare_test_response request(const bare_app *app, bare_method method, const char *path,
                                  const bare_header *headers, size_t count, const char *body, int expect)
{
    bare_test_response response;
    bare_status status = bare_test_request(app, &(bare_test_input){.method = method, .target = path,
        .headers = headers, .header_count = count, .body = app_string(body)}, &response);
    if (status != BARE_OK || response.code != expect)
        fprintf(stderr, "%s %s: wanted %d, got %d %.*s\n", bare_method_name(method), path, expect,
                response.code, (int)response.body.len, response.body.data ? response.body.data : "");
    assert(status == BARE_OK);
    assert(response.code == expect);
    return response;
}

static void expect_body(bare_test_response response, const char *text)
{
    if (text) assert(strstr(response.body.data, text));
    bare_test_response_destroy(&response);
}

static void read_etag(const bare_app *app, const char *path, const bare_header *headers, char tag[35])
{
    bare_test_response response = request(app, BARE_GET, path, headers, 2, NULL, 200);
    bare_str etag = bare_test_header(&response, "ETag");
    assert(etag.len == 34);
    memcpy(tag, etag.data, etag.len);
    tag[etag.len] = 0;
    bare_test_response_destroy(&response);
}

static void write_safety(app_state *state, const bare_app *app, const bare_header *base)
{
    const char *path = "/api/workspaces/acme/issues/private-draft";
    const char *input = "{\"title\":\"Updated\"}";
    char tag[35];
    bare_header headers[] = {base[0], base[1], {"If-Match", tag}, {"Idempotency-Key", "edit-1"}};
    read_etag(app, path, headers, tag);
    int64_t jobs = number(state->db, "SELECT count(*) FROM bare_jobs");
    expect_body(request(app, BARE_PATCH, path, headers, 2, input, 428), NULL);
    bare_test_response first = request(app, BARE_PATCH, path, headers, 4, input, 200);
    bare_test_response replay = request(app, BARE_PATCH, path, headers, 4, input, 200);
    assert(app_equals(bare_test_header(&replay, "Idempotency-Replayed"), "true"));
    assert(first.body.len == replay.body.len && !memcmp(first.body.data, replay.body.data, first.body.len));
    assert(!app_equals(bare_test_header(&replay, "ETag"), tag));
    expect_body(first, "Updated");
    expect_body(replay, "Updated");
    expect_body(request(app, BARE_PATCH, path, headers, 4, "{\"title\":\"Different\"}", 409), NULL);
    expect_body(request(app, BARE_PATCH, path, headers, 3, input, 412), NULL);
    assert(number(state->db, "SELECT count(*) FROM bare_jobs") == jobs + 1);
    assert(number(state->db, "SELECT count(*) FROM bare_idempotency") == 1);

    const char *collection = "/api/workspaces/acme/issues";
    const char *created = "/api/workspaces/acme/issues/retry-example";
    const char *new_issue = "{\"issue_id\":\"retry-example\",\"title\":\"Created once\"}";
    const bare_header create_headers[] = {base[0], base[1], {"Idempotency-Key", "create-1"}};
    expect_body(request(app, BARE_POST, collection, create_headers, 3, new_issue, 200), "Created once");
    replay = request(app, BARE_POST, collection, create_headers, 3, new_issue, 200);
    assert(app_equals(bare_test_header(&replay, "Idempotency-Replayed"), "true"));
    expect_body(replay, "Created once");
    assert(number(state->db, "SELECT count(*) FROM bare_jobs") == jobs + 2);

    read_etag(app, created, headers, tag);
    headers[3].value = "delete-1";
    expect_body(request(app, BARE_DELETE, created, headers, 4, NULL, 200), "deleted");
    replay = request(app, BARE_DELETE, created, headers, 4, NULL, 200);
    assert(app_equals(bare_test_header(&replay, "Idempotency-Replayed"), "true"));
    expect_body(replay, "deleted");
    expect_body(request(app, BARE_GET, created, headers, 2, NULL, 404), NULL);
    assert(number(state->db, "SELECT count(*) FROM bare_jobs") == jobs + 3);
    assert(number(state->db, "SELECT count(*) FROM bare_idempotency") == 3);
}

static void actor_rate_cases(void)
{
    app_test test;
    assert(app_test_open(&test, 100000) == BARE_OK);
    const char *path = "/api/workspaces/acme/issues";
    bare_rate_limiter *limit, *other_limit;
    assert(app_rate_open(&test.app, 1, 60, APP_RATE_ACCOUNT, true, &limit) == BARE_OK);
    bare_db *other;
    assert(bare_db_open(&(bare_db_options){.path = test.database}, &other) == BARE_OK);
    app_state second = test.app;
    second.db = other;
    assert(app_rate_open(&second, 1, 60, APP_RATE_ACCOUNT, true, &other_limit) == BARE_OK);
    test.routes = app_routes(&test.app);
    bare_test_response response;
    assert(app_test_send(&test, BARE_GET, path, (bare_str){0}, &response) == BARE_OK && response.code == 401);
    expect_body(response, NULL);
    assert(app_test_as(&test, TEST_OWNER, TEST_API) == BARE_OK);
    assert(app_test_send(&test, BARE_GET, path, (bare_str){0}, &response) == BARE_OK && response.code == 200);
    expect_body(response, NULL);
    test.routes = app_routes(&second);
    assert(app_test_send(&test, BARE_GET, path, (bare_str){0}, &response) == BARE_OK && response.code == 429);
    assert(bare_test_header(&response, "Retry-After").data);
    expect_body(response, NULL);
    assert(app_test_as(&test, TEST_MEMBER, TEST_API) == BARE_OK);
    assert(app_test_send(&test, BARE_GET, path, (bare_str){0}, &response) == BARE_OK && response.code == 200);
    expect_body(response, NULL);
    bare_rate_close(other_limit);
    bare_rate_close(limit);
    assert(bare_db_close(other) == BARE_OK);
    app_test_close(&test);
}

static void rollout_cases(void)
{
    app_test test;
    assert(app_test_open(&test, 100000) == BARE_OK);
    char *set[] = {"app", "flags", "set", "issue-search", "0"};
    char *override[] = {"app", "flags", "override", "issue-search", "acme", "on", "2"};
    assert(app_workspace_controls(&test.app, 5, set) == BARE_OK);
    assert(app_workspace_controls(&test.app, 7, override) == BARE_OK);
    assert(app_test_as(&test, TEST_OWNER, TEST_API) == BARE_OK);
    const char *path = "/api/workspaces/acme/issues?q=Welcome";
    bare_test_response response;
    assert(app_test_send(&test, BARE_GET, path, (bare_str){0}, &response) == BARE_OK && response.code == 200);
    expect_body(response, "public-draft");
    assert(app_test_advance(&test, 2) == BARE_OK);
    assert(app_test_send(&test, BARE_GET, path, (bare_str){0}, &response) == BARE_OK && response.code == 404);
    expect_body(response, NULL);
    bare_rollout_rule rule = {.feature = BARE_STR("issue-search"), .subject = BARE_STR("acme"),
        .now = test.now, .configured = true, .basis_points = 10000,
        .override = BARE_ROLLOUT_OFF, .expires_at = test.now};
    bare_rollout_decision decision;
    assert(bare_rollout_evaluate(&rule, &decision) == BARE_OK && decision.override_expired &&
        decision.enabled && decision.source == BARE_ROLLOUT_COHORT);
    rule.basis_points = decision.bucket;
    assert(bare_rollout_evaluate(&rule, &decision) == BARE_OK && !decision.enabled);
    ++rule.basis_points;
    assert(bare_rollout_evaluate(&rule, &decision) == BARE_OK && decision.enabled);
#ifndef BARE_API_ONLY
    test.app.admin_enabled = true;
    assert(app_admin_operator(&test.app, 1, true) == BARE_OK);
    assert(app_test_as(&test, TEST_OWNER, TEST_BROWSER) == BARE_OK);
    assert(app_test_send(&test, BARE_GET, "/admin/audit", (bare_str){0}, &response) == BARE_OK && response.code == 200);
    expect_body(response, "/admin/rollouts?flag=issue-search");
    assert(app_test_send(&test, BARE_GET, "/admin/rollouts?flag=issue-search", (bare_str){0}, &response) ==
        BARE_OK && response.code == 200);
    expect_body(response, "Expired");
    assert(app_test_as(&test, TEST_MEMBER, TEST_BROWSER) == BARE_OK);
    assert(app_test_send(&test, BARE_GET, "/admin/rollouts?flag=issue-search", (bare_str){0}, &response) ==
        BARE_OK && response.code == 404);
    expect_body(response, NULL);
#endif
    app_test_close(&test);
}

static bare_status record_token(const bare_row *row, void *context)
{
    assert(bare_row_get(row, 1).i64 > 0);
    return app_copy_column(row, 0, context, 65);
}

static void validation_cases(const bare_app *app, const bare_header *headers)
{
    bare_validation errors;
    issue_create_input input = {.workspace_id = BARE_STR("acme"), .issue_id = BARE_STR("Bad!"),
        .title = BARE_STR(" \t "), .has_private = true, .private = false};
    assert(issue_create_input_validate(&input, &errors) == BARE_BAD_INPUT);
    assert(errors.count == 2 && !errors.truncated);
    assert(!strcmp(errors.issues[0].field, "issue_id") && errors.issues[0].code == BARE_FIELD_FORMAT);
    assert(!strcmp(errors.issues[1].field, "title") && errors.issues[1].code == BARE_FIELD_BLANK);
    input.issue_id = BARE_STR("good-name");
    input.title = BARE_STR("Valid title");
    assert(issue_create_input_validate(&input, &errors) == BARE_OK && errors.count == 0);

    const char *list = "/api/workspaces/acme/issues?limit=0&sort=wrong&status=fake";
    bare_test_response response = request(app, BARE_GET, list, headers, 2, NULL, 422);
    assert(strstr(response.body.data, "\"field\":\"limit\",\"source\":\"query\",\"code\":\"too_small\""));
    assert(strstr(response.body.data, "\"field\":\"sort\",\"source\":\"query\",\"code\":\"choice\""));
    expect_body(response, "\"field\":\"status\",\"source\":\"query\",\"code\":\"choice\"");
    const char *issue = "/api/workspaces/acme/issues/private-draft";
    response = request(app, BARE_PATCH, issue, headers, 2,
                       "{\"private\":null,\"sensitive-key\":\"sensitive-value\"}", 422);
    assert(!strstr(response.body.data, "sensitive"));
    assert(strstr(response.body.data, "\"field\":\"private\",\"source\":\"body\",\"code\":\"type\""));
    assert(strstr(response.body.data, "\"source\":\"body\",\"code\":\"unknown\""));
    expect_body(response, "\"field\":\"title\",\"source\":\"body\",\"code\":\"required\"");
    expect_body(request(app, BARE_PATCH, issue, headers, 2, "{\"title\":\"\"}", 422),
                "\"code\":\"too_short\"");
    expect_body(request(app, BARE_PATCH, issue, headers, 2,
                        "{\"title\":\"One\",\"title\":\"Two\"}", 422), "\"code\":\"duplicate\"");
    expect_body(request(app, BARE_PATCH, issue, headers, 2, "{\"title\":{}}", 422),
                "\"code\":\"malformed\"");
    response = request(app, BARE_GET, issue, headers, 2, NULL, 200);
    assert(!strstr(response.body.data, "sensitive") && !strstr(response.body.data, "\"title\":\"\""));
    bare_test_response_destroy(&response);
    for (size_t i = 0; i <= BARE_VALIDATION_LIMIT; ++i)
        bare_validation_add(&errors, "title", BARE_BODY_FIELD, BARE_FIELD_INVALID);
    assert(errors.count == BARE_VALIDATION_LIMIT && errors.truncated);

    char *schema = bare_openapi(app, "Test", NULL);
    assert(schema && strstr(schema, "\"x-nonblank\": true") && strstr(schema, "\"maximum\": 50") &&
        strstr(schema, "\"maxItems\": 32"));
    free(schema);
}

static bare_status enqueue_then_fail(bare_tx *tx, void *context)
{
    (void)context;
    assert(bare_tx_exec(tx, "UPDATE issues SET title='rollback' WHERE workspace='acme' AND slug='legacy'",
                        NULL, 0, NULL) == BARE_OK);
    assert(bare_job_enqueue(tx, &(bare_job_input){.kind = BARE_STR("issue_changed"),
        .payload = BARE_STR("rollback"), .locale = BARE_STR("de"), .max_attempts = 2}) == BARE_OK);
    return BARE_CONFLICT;
}

static void schedule_cases(bare_db *db)
{
    bare_schedule_spec retention = {.name = BARE_STR("clock-test"), .every_seconds = 60,
        .offset_seconds = 5, .job = {.kind = BARE_STR("scheduled-fixture"),
            .locale = BARE_STR("de"), .max_attempts = 2}};
    size_t queued;
    assert(bare_schedule_tick(db, &retention, 1, 1, &queued) == BARE_OK && queued == 0);
    assert(bare_schedule_tick(db, &retention, 1, 5, &queued) == BARE_OK && queued == 1);
    assert(bare_schedule_tick(db, &retention, 1, 5, &queued) == BARE_OK && queued == 0);
    assert(bare_schedule_tick(db, &retention, 1, 200, &queued) == BARE_OK && queued == 1);
    assert(bare_schedule_tick(db, &retention, 1, 120, &queued) == BARE_OK && queued == 0);
    assert(number(db, "SELECT count(*) FROM bare_jobs WHERE kind='scheduled-fixture' AND locale='de'") == 2);
    assert(number(db, "SELECT max(available_at) FROM bare_jobs WHERE kind='scheduled-fixture'") == 185);
    assert(number(db, "SELECT missed_runs FROM bare_schedules WHERE name='clock-test'") == 2);
    const bare_schedule_spec changes[] = {
        {.name = BARE_STR("rollback"), .every_seconds = 1, .job = retention.job},
        {.name = retention.name, .every_seconds = 59, .job = retention.job},
    };
    assert(bare_schedule_tick(db, changes, 2, 200, &queued) == BARE_CONFLICT && queued == 0);
    assert(number(db, "SELECT count(*) FROM bare_schedules WHERE name='rollback'") == 0);
    assert(number(db, "SELECT count(*) FROM bare_jobs WHERE kind='scheduled-fixture'") == 2);
}

static bare_status audit_abort(bare_tx *tx, void *context)
{
    const char *statement = *(bool *)context ?
        "CREATE TRIGGER reject_transfer BEFORE INSERT ON bare_audit"
        " WHEN NEW.action='owner.transferred' BEGIN SELECT RAISE(ABORT,'fixture'); END" :
        "DROP TRIGGER reject_transfer";
    return bare_tx_exec(tx, statement, NULL, 0, NULL);
}

static const verified_identity owner = {
    .issuer = {"https://fixture.invalid", sizeof("https://fixture.invalid") - 1},
    .subject = {"owner", 5}, .email = {"owner@example.test", 18},
};

static const verified_identity other = {
    .issuer = {"https://fixture.invalid", sizeof("https://fixture.invalid") - 1},
    .subject = {"elsewhere", 9}, .email = {"other@example.test", 18},
};

static const verified_identity invitee = {
    .issuer = {"https://fixture.invalid", sizeof("https://fixture.invalid") - 1},
    .subject = {"invitee", 7}, .email = {"invitee@example.test", 20},
};

#ifndef BARE_API_ONLY
static bare_status seed_failed_job(bare_tx *tx, void *context)
{
    (void)context;
    return bare_job_enqueue(tx, &(bare_job_input){.kind = BARE_STR("operator-test"), .payload = BARE_STR("fixture"),
        .locale = BARE_STR("de"), .available_at = 0, .max_attempts = 1});
}

static void retry_cases(app_state *state, const bare_app *app, const char *owner_session)
{
    assert(bare_db_write(state->db, NULL, seed_failed_job, NULL) == BARE_OK);
    bare_job first;
    assert(bare_job_claim(state->db, app_now(state), 10, &first) == BARE_OK);
    assert(!strcmp(first.kind, "operator-test") && first.attempt == 1);
    assert(bare_job_fail(state->db, app_now(state), &first) == BARE_OK);
    state->admin_enabled = true;
    char cookie[90], path[100], form[75];
    snprintf(cookie, sizeof(cookie), "bare_session=%s", owner_session);
    snprintf(path, sizeof(path), "/admin/jobs/%lld/retry", (long long)first.id);
    const bare_header headers[] = {{"Cookie", cookie}, {"Content-Type", "application/x-www-form-urlencoded"}};
    assert(app_admin_operator(state, 1, true) == BARE_OK);
    expect_body(request(app, BARE_POST, path, headers, 2, "csrf=invalid", 403), NULL);
    bare_test_response response = request(app, BARE_GET, "/admin/jobs", headers, 1, NULL, 200);
    assert(strstr(response.body.data, path));
    const char *csrf = strstr(response.body.data, "name=\"csrf\" value=\"");
    assert(csrf);
    snprintf(form, sizeof(form), "csrf=%.64s", csrf + strlen("name=\"csrf\" value=\""));
    bare_test_response_destroy(&response);
    assert(app_admin_operator(state, 1, false) == BARE_OK);
    expect_body(request(app, BARE_POST, path, headers, 2, form, 404), NULL);
    assert(app_admin_operator(state, 1, true) == BARE_OK);
    expect_body(request(app, BARE_POST, path, headers, 2, form, 303), NULL);
    expect_body(request(app, BARE_POST, path, headers, 2, form, 409), NULL);
    assert(number(state->db, "SELECT attempts FROM bare_jobs WHERE kind='operator-test' AND state='pending'") == 1);
    assert(bare_job_ack(state->db, app_now(state), &first) == BARE_CONFLICT);
    assert(app_admin_operator(state, 1, false) == BARE_OK);
    state->admin_enabled = false;
}

static void browser_cases(app_state *state, const bare_app *app, const char *member_session, const char *owner_session)
{
    char member_cookie[90], owner_cookie[90];
    snprintf(member_cookie, sizeof(member_cookie), "bare_session=%s", member_session);
    snprintf(owner_cookie, sizeof(owner_cookie), "bare_session=%s", owner_session);
    const bare_header member_headers[] = {{"Cookie", member_cookie}};
    const bare_header owner_headers[] = {{"Cookie", owner_cookie}};
    expect_body(request(app, BARE_GET, "/admin", owner_headers, 1, NULL, 404), NULL);
    state->admin_enabled = true;
    expect_body(request(app, BARE_GET, "/admin", owner_headers, 1, NULL, 404), NULL);
    assert(app_admin_operator(state, 1, true) == BARE_OK);
    expect_body(request(app, BARE_GET, "/admin", owner_headers, 1, NULL, 200), "Operator console");
    expect_body(request(app, BARE_GET, "/admin/jobs", owner_headers, 1, NULL, 200), "<h1 class=");
    expect_body(request(app, BARE_GET, "/admin/schedules", owner_headers, 1, NULL, 200), "Recurring jobs");
    expect_body(request(app, BARE_GET, "/admin/schedules", member_headers, 1, NULL, 404), NULL);
    expect_body(request(app, BARE_GET, "/admin/audit", member_headers, 1, NULL, 404), NULL);
    expect_body(request(app, BARE_GET, "/admin/audit?workspace=acme&action=invitation.accepted",
                        owner_headers, 1, NULL, 200), "invitation.accepted</th>");
    expect_body(request(app, BARE_GET, "/admin/audit?workspace=other&action=invitation.accepted",
                        owner_headers, 1, NULL, 200), "No audit events match.");
    expect_body(request(app, BARE_GET, "/admin/audit?workspace=&action=",
                        owner_headers, 1, NULL, 200), "Audit trail");
    expect_body(request(app, BARE_GET, "/admin/activity", member_headers, 1, NULL, 404), NULL);
    assert(app_admin_operator(state, 1, false) == BARE_OK);
    expect_body(request(app, BARE_GET, "/admin", owner_headers, 1, NULL, 404), NULL);
    state->admin_enabled = false;
    bare_test_response response = request(app, BARE_GET, "/workspaces/acme/issues", member_headers, 1, NULL, 200);
    assert(!strstr(response.body.data, "Confidential") && !strstr(response.body.data, "Foreign"));
    expect_body(response, "<!doctype html>");
    expect_body(request(app, BARE_GET, "/workspaces/acme/issues/private-draft", member_headers, 1, NULL, 404), NULL);
    expect_body(request(app, BARE_GET, "/workspaces/other/issues", member_headers, 1, NULL, 404), NULL);
    response = request(app, BARE_GET, "/workspaces/acme/issues/private-draft", owner_headers, 1, NULL, 200);
    const char *csrf = strstr(response.body.data, "name=\"csrf\" value=\"");
    assert(csrf);
    csrf += strlen("name=\"csrf\" value=\"");
    const char *revision = strstr(response.body.data, "name=\"revision\" value=\"");
    assert(revision);
    revision += strlen("name=\"revision\" value=\"");
    char form[200];
    snprintf(form, sizeof(form), "csrf=%.64s&revision=%.32s&title=Escaped+%%3Ctag%%3E", csrf, revision);
    bare_test_response_destroy(&response);
    bare_header partial[] = {owner_headers[0], {"Content-Type", "application/x-www-form-urlencoded"},
        {"HX-Request", "true"}, {"HX-Request-Type", "partial"}};
    response = request(app, BARE_POST, "/workspaces/acme/issues/private-draft", partial, 4, form, 200);
    assert(!strstr(response.body.data, "<!doctype html>"));
    assert(bare_test_header(&response, "Vary").data);
    expect_body(response, "Escaped &lt;tag&gt;");
    expect_body(request(app, BARE_POST, "/workspaces/acme/issues/private-draft", partial, 4, form, 412),
                "Review the current title");
    char *end = strstr(form, "&title=");
    assert(end);
    end[strlen("&title=")] = '\0';
    expect_body(request(app, BARE_POST, "/workspaces/acme/issues/private-draft", partial, 4, form, 422),
                "Enter a title");
    expect_body(request(app, BARE_POST, "/workspaces/acme/issues/private-draft", partial, 4,
                        "csrf=fake&title=Denied", 403), NULL);
    const bare_header history[] = {owner_headers[0], {"HX-Request", "true"},
        {"HX-Request-Type", "partial"}, {"HX-History-Restore-Request", "true"}};
    expect_body(request(app, BARE_GET, "/workspaces/acme/issues/private-draft", history, 4, NULL, 200),
                "<!doctype html>");
    response = request(app, BARE_GET, "/workspaces/acme/issues/private-draft", partial + 2, 2, NULL, 200);
    assert(app_equals(bare_test_header(&response, "HX-Redirect"), "/sign-in"));
    bare_test_response_destroy(&response);
}
#endif

static void app_testkit_cases(void)
{
    app_test test;
    assert(app_test_open(&test, 100000) == BARE_OK);
    const char *path = "/api/workspaces/acme/issues/private-draft";
    bare_test_response response;
    bare_job job;
    assert(app_test_as(&test, TEST_MEMBER, TEST_API) == BARE_OK);
    assert(app_test_send(&test, BARE_GET, path, (bare_str){0}, &response) == BARE_OK && response.code == 404);
    expect_body(response, NULL);
    assert(app_test_as(&test, TEST_OUTSIDER, TEST_API) == BARE_OK);
    assert(app_test_send(&test, BARE_PATCH, path, BARE_STR("{\"title\":\"Denied\"}"), &response) == BARE_OK &&
           response.code == 404);
    expect_body(response, NULL);
    assert(app_test_pending(&test, BARE_STR("issue_changed"), &job) == BARE_NOT_FOUND);
    assert(app_test_as(&test, TEST_OWNER, TEST_API) == BARE_OK);
    const bare_header authorization[] = {{"Authorization", test.credential}, {"Content-Type", "application/json"}};
    char tag[35];
    read_etag(&test.routes, path, authorization, tag);
    const bare_header match = {"If-Match", tag};
    assert(app_test_send_with_header(&test, BARE_PATCH, path, BARE_STR("{\"title\":\"Ready\"}"), match,
                                     &response) == BARE_OK && response.code == 200);
    expect_body(response, "Ready");
    assert(app_test_pending(&test, BARE_STR("issue_changed"), &job) == BARE_OK && !strcmp(job.locale, "de"));
    assert(app_test_run_job(&test) == BARE_OK);
    char message[4096];
    assert(app_test_mail(&test, job.id, message, sizeof(message)) == BARE_OK);
    assert(strstr(message, "Subject: =?UTF-8?B?") && strstr(message, "multipart/alternative"));
    assert(app_test_advance(&test, 86401) == BARE_OK);
    assert(app_test_send(&test, BARE_GET, path, (bare_str){0}, &response) == BARE_OK && response.code == 401);
    expect_body(response, NULL);
#ifndef BARE_API_ONLY
    assert(app_test_as(&test, TEST_OWNER, TEST_BROWSER) == BARE_OK);
    assert(app_test_send(&test, BARE_GET, "/workspaces/acme/settings", (bare_str){0}, &response) == BARE_OK &&
           response.code == 200);
    const char *csrf = strstr(response.body.data, "name=\"csrf\" value=\"");
    assert(csrf);
    char form[145];
    snprintf(form, sizeof(form), "csrf=%.64s&role=member&email=new%%40example.test",
             csrf + sizeof("name=\"csrf\" value=\"") - 1);
    expect_body(response, NULL);
    assert(app_test_send(&test, BARE_POST, "/workspaces/acme/invitations", app_string(form), &response) == BARE_OK &&
           response.code == 200);
    expect_body(response, "Delivery is queued");
    assert(app_test_pending(&test, BARE_STR("send_invitation"), &job) == BARE_OK);
    assert(app_test_run_job(&test) == BARE_OK);
    assert(app_test_mail(&test, job.id, message, sizeof(message)) == BARE_OK);
    assert(strstr(message, "To: new@example.test") && strstr(message, "text/html; charset=UTF-8"));
#endif
    app_test_close(&test);
}

int main(int argc, char **argv)
{
    umask(0077);
    if (argc > 1) {
        if (argc == 3 && !strcmp(argv[1], "--seed")) {
            bare_status status = app_test_seed_file(argv[2]);
            if (status == BARE_OK) return 0;
            fputs(status == BARE_CONFLICT ? "Demo database already exists. Choose a new path.\n"
                                         : "Could not seed the demo database. Check the directory.\n", stderr);
            return 1;
        }
        return 2;
    }
    app_testkit_cases();
    actor_rate_cases();
    rollout_cases();
    const char *tmp = getenv("TMPDIR");
    char directory[PATH_MAX];
    int bytes = snprintf(directory, sizeof(directory), "%s/bare-app-test-XXXXXX", tmp && *tmp ? tmp : "/tmp");
    assert(bytes > 0 && (size_t)bytes < sizeof(directory));
    assert(mkdtemp(directory));
    char path[PATH_MAX + 16], backup[PATH_MAX + 16];
    snprintf(path, sizeof(path), "%s/working.db", directory);
    snprintf(backup, sizeof(backup), "%s/backup.db", directory);
    int64_t now = 1000;
    app_state state = {.clock = {fake_clock, &now}, .default_locale = "de", .secure_cookie = true};
    assert(bare_db_open(&(bare_db_options){.path = path, .cache_kib = 512}, &state.db) == BARE_OK);
    assert(bare_db_migrate(state.db, app_migrations, 1, BARE_MIGRATE_APPLY, NULL, NULL) == BARE_OK);
    char legacy_token[65], legacy_id[65], listed[65] = {0};
    assert(app_secret(legacy_token) == BARE_OK);
    assert(app_digest(app_string(legacy_token), legacy_id));
    bare_str old_digest = app_string(legacy_id);
    assert(bare_db_write(state.db, NULL, old_rows, &old_digest) == BARE_OK);
    assert(bare_db_backup(state.db, backup) == BARE_OK);
    assert(bare_db_backup(state.db, backup) == BARE_CONFLICT);
    assert(bare_db_migrate(state.db, app_migrations, app_migration_count, BARE_MIGRATE_APPLY, NULL, NULL) == BARE_OK);
    assert(number(state.db, "SELECT priority FROM issues WHERE slug='legacy'") == 1);
    assert(app_tokens_list(&state, BARE_STR("acme"), 1, record_token, listed) == BARE_OK);
    assert(!strcmp(listed, legacy_id));
    assert(strcmp(listed, legacy_token));
    assert(app_token_revoke(&state, BARE_STR("other"), 1, app_string(listed)) == BARE_NOT_FOUND);
    assert(app_token_revoke(&state, BARE_STR("acme"), 2, app_string(listed)) == BARE_NOT_FOUND);
    assert(app_token_revoke(&state, BARE_STR("acme"), 1, BARE_STR("invalid")) == BARE_BAD_INPUT);
    bare_app app = app_routes(&state);
    char legacy_bearer[80];
    snprintf(legacy_bearer, sizeof(legacy_bearer), "Bearer %s", legacy_token);
    const bare_header legacy[] = {{"Authorization", legacy_bearer}};
    expect_body(request(&app, BARE_GET, "/api/workspaces/acme/issues", legacy, 1, NULL, 200), "legacy");
    assert(app_token_revoke(&state, BARE_STR("acme"), 1, app_string(legacy_id)) == BARE_OK);
    assert(app_token_revoke(&state, BARE_STR("acme"), 1, app_string(legacy_id)) == BARE_NOT_FOUND);
    expect_body(request(&app, BARE_GET, "/api/workspaces/acme/issues", legacy, 1, NULL, 401), NULL);

    bare_migration *broken = calloc(app_migration_count + 1, sizeof(*broken));
    assert(broken);
    memcpy(broken, app_migrations, app_migration_count * sizeof(*broken));
    broken[app_migration_count] = (bare_migration){.id = "9999_bad",
        .sql = "CREATE TABLE accidental(id INTEGER); COMMIT;"};
    assert(bare_db_migrate(state.db, broken, app_migration_count + 1, BARE_MIGRATE_APPLY, NULL, NULL) != BARE_OK);
    assert(number(state.db, "SELECT count(*) FROM sqlite_schema WHERE name='accidental'") == 0);
    assert(number(state.db, "SELECT count(*) FROM bare_migrations") == (int64_t)app_migration_count);
    broken[0].sql = "SELECT 42;";
    assert(bare_db_migrate(state.db, broken, app_migration_count + 1, BARE_MIGRATE_STATUS, NULL, NULL) == BARE_CONFLICT);
    free(broken);
    bare_db *restored;
    assert(bare_db_open(&(bare_db_options){.path = backup}, &restored) == BARE_OK);
    assert(number(restored, "SELECT count(*) FROM issues") == 4);
    assert(number(restored, "SELECT count(*) FROM bare_migrations") == 1);
    assert(bare_db_migrate(restored, app_migrations, app_migration_count, BARE_MIGRATE_APPLY, NULL, NULL) == BARE_OK);
    assert(number(restored, "SELECT priority FROM issues WHERE slug='legacy'") == 1);
    assert(bare_db_close(restored) == BARE_OK);

    char invitation[65], expired[65], owner_session[65], member_session[65], duplicate[65], workspace[41];
    assert(app_sign_in(&state, NULL, &invitee, (bare_str){0}, duplicate, workspace) == BARE_FORBIDDEN);
    assert(app_invite(&state, NULL, NULL, BARE_STR("acme"), invitee.email, BARE_STR("member"), expired) == BARE_OK);
    now += 86400;
    assert(app_sign_in(&state, NULL, &invitee, app_string(expired), duplicate, workspace) == BARE_FORBIDDEN);
    assert(app_invite(&state, NULL, NULL, BARE_STR("acme"), invitee.email, BARE_STR("member"), invitation) == BARE_OK);
    assert(app_sign_in(&state, NULL, &other, app_string(invitation), duplicate, workspace) == BARE_FORBIDDEN);
    assert(app_sign_in(&state, NULL, &invitee, app_string(invitation), member_session, workspace) == BARE_OK);
    assert(!strcmp(workspace, "acme"));
    assert(app_sign_in(&state, NULL, &invitee, app_string(invitation), duplicate, workspace) == BARE_FORBIDDEN);
    assert(app_sign_in(&state, NULL, &owner, (bare_str){0}, owner_session, workspace) == BARE_OK);
    actor linking = {.user_id = 1};
    assert(app_digest(app_string(owner_session), linking.digest));
    verified_identity second_account = {.issuer = owner.issuer, .subject = BARE_STR("owner-linked"),
                                        .email = owner.email, .authenticated_at = now - 121};
    assert(app_link_account(&state, NULL, &linking, &second_account, duplicate) == BARE_FORBIDDEN);
    second_account.authenticated_at = now;
    assert(app_link_account(&state, NULL, &linking, &second_account, duplicate) == BARE_OK);
    assert(app_link_account(&state, NULL, &linking, &second_account, owner_session) == BARE_UNAUTHENTICATED);
    assert(app_digest(app_string(duplicate), linking.digest));
    assert(app_link_account(&state, NULL, &linking, &second_account, owner_session) == BARE_CONFLICT);
    assert(app_sign_in(&state, NULL, &second_account, (bare_str){0}, owner_session, workspace) == BARE_OK);
    char raw[65], owner_bearer[80], member_bearer[80];
    assert(app_token(&state, BARE_STR("acme"), 1, raw) == BARE_OK);
    snprintf(owner_bearer, sizeof(owner_bearer), "Bearer %s", raw);
    assert(app_token(&state, BARE_STR("acme"), 3, raw) == BARE_OK);
    snprintf(member_bearer, sizeof(member_bearer), "Bearer %s", raw);
    const bare_header member[] = {{"Authorization", member_bearer}, {"Content-Type", "application/json"}};
    const bare_header authorized[] = {{"Authorization", owner_bearer}, {"Content-Type", "application/json"}};
    const char *private_path = "/api/workspaces/acme/issues/private-draft";
    bare_test_response response = request(&app, BARE_GET, "/api/workspaces/acme/issues?limit=2", member, 2, NULL, 200);
    assert(!strstr(response.body.data, "private-draft"));
    expect_body(response, "public-draft");
    expect_body(request(&app, BARE_GET, "/api/workspaces/acme/issues?limit=1&sort=-slug",
                        member, 2, NULL, 200), "public-draft");
    expect_body(request(&app, BARE_GET, "/api/workspaces/acme/issues?q=Legacy", member, 2, NULL, 200), "legacy");
    response = request(&app, BARE_GET, "/api/workspaces/acme/issues?q=Confidential", member, 2, NULL, 200);
    assert(!strstr(response.body.data, "private-draft") && !strstr(response.body.data, "foreign-draft"));
    expect_body(response, "[]");
    response = request(&app, BARE_GET, "/api/workspaces/acme/issues?q=Confidential", authorized, 2, NULL, 200);
    assert(!strstr(response.body.data, "foreign-draft"));
    expect_body(response, "private-draft");
    expect_body(request(&app, BARE_GET, "/api/workspaces/acme/issues?q=%22Public%22&status=draft&limit=1",
                        member, 2, NULL, 200), "public-draft");
    char *pause_search[] = {"app", "flags", "set", "issue-search", "0"};
    assert(app_workspace_controls(&state, 5, pause_search) == BARE_OK);
    expect_body(request(&app, BARE_GET, "/api/workspaces/acme/issues?q=Public", authorized, 2, NULL, 404), NULL);
    char *enable_search[] = {"app", "flags", "override", "issue-search", "acme", "on"};
    assert(app_workspace_controls(&state, 6, enable_search) == BARE_OK);
    expect_body(request(&app, BARE_GET, "/api/workspaces/acme/issues?q=Public", authorized, 2, NULL, 200), "public-draft");
    expect_body(request(&app, BARE_GET, "/api/workspaces/other/issues?q=Foreign", authorized, 2, NULL, 404), NULL);
    char *cap_issues[] = {"app", "quotas", "set", "acme", "3", "unlimited", "unlimited"};
    assert(app_workspace_controls(&state, 7, cap_issues) == BARE_OK);
    expect_body(request(&app, BARE_POST, "/api/workspaces/acme/issues", member, 2,
                        "{\"issue_id\":\"over-quota\",\"title\":\"Denied\"}", 409), NULL);
    cap_issues[4] = "unlimited";
    assert(app_workspace_controls(&state, 7, cap_issues) == BARE_OK);
    expect_body(request(&app, BARE_GET, "/api/workspaces/acme/issues?sort=other",
                        member, 2, NULL, 422), NULL);
    expect_body(request(&app, BARE_GET, private_path, member, 2, NULL, 404), NULL);
    expect_body(request(&app, BARE_PATCH, private_path, member, 2, "{\"title\":\"No\"}", 404), NULL);
    expect_body(request(&app, BARE_GET, "/api/workspaces/other/issues", authorized, 2, NULL, 404), NULL);
    expect_body(request(&app, BARE_PATCH, "/api/workspaces/other/issues/foreign-draft", authorized, 2,
                        "{\"title\":\"No\"}", 404), NULL);
#ifndef BARE_API_ONLY
    browser_cases(&state, &app, member_session, owner_session);
#endif
    validation_cases(&app, authorized);
    write_safety(&state, &app, authorized);
    expect_body(request(&app, BARE_GET, "/api/workspaces/acme/issues?q=Confidential", authorized, 2, NULL, 200), "[]");
    expect_body(request(&app, BARE_GET, "/api/workspaces/acme/issues?q=Updated", authorized, 2, NULL, 200), "private-draft");
    expect_body(request(&app, BARE_POST, "/api/workspaces/acme/issues", member, 2,
                        "{\"issue_id\":\"invited\",\"title\":\"Hello\"}", 200), "invited");
    expect_body(request(&app, BARE_PATCH, "/api/workspaces/acme/issues/invited", member, 2,
                        "{\"title\":\"Hello\",\"private\":true}", 403), NULL);

    int64_t jobs = number(state.db, "SELECT count(*) FROM bare_jobs");
    assert(jobs >= 2);
    assert(bare_db_write(state.db, NULL, enqueue_then_fail, NULL) == BARE_CONFLICT);
    assert(number(state.db, "SELECT count(*) FROM bare_jobs") == jobs);
    assert(number(state.db, "SELECT count(*) FROM issues WHERE title='rollback'") == 0);
    bare_job first, repeated;
    assert(bare_job_claim(state.db, now, 5, &first) == BARE_OK);
    assert(!strcmp(first.locale, "de"));
    assert(bare_job_claim(state.db, now + 5, 5, &repeated) == BARE_OK);
    assert(first.id == repeated.id && repeated.attempt == first.attempt + 1);
    assert(bare_job_ack(state.db, now + 5, &first) == BARE_CONFLICT);
    assert(bare_job_ack(state.db, now + 5, &repeated) == BARE_OK);
    assert(bare_job_ack(state.db, now + 5, &repeated) == BARE_CONFLICT);
#ifndef BARE_API_ONLY
    retry_cases(&state, &app, owner_session);
#endif

    actor owning = {.user_id = 1}, belonging = {.user_id = 3};
    assert(app_change_member(&state, NULL, &belonging, BARE_STR("acme"), 1, false) == BARE_FORBIDDEN);
    assert(bare_db_write(state.db, NULL, audit_abort, &(bool){true}) == BARE_OK);
    assert(app_change_member(&state, NULL, &owning, BARE_STR("acme"), 3, true) != BARE_OK);
    assert(number(state.db, "SELECT user_id FROM memberships WHERE workspace='acme' AND role='owner'") == 1);
    assert(number(state.db, "SELECT count(*) FROM bare_audit WHERE action='owner.transferred'") == 0);
    assert(bare_db_write(state.db, NULL, audit_abort, &(bool){false}) == BARE_OK);
    assert(app_change_member(&state, NULL, &owning, BARE_STR("acme"), 3, true) == BARE_OK);
    assert(number(state.db, "SELECT user_id FROM memberships WHERE workspace='acme' AND role='owner'") == 3);
    assert(number(state.db, "SELECT count(*) FROM bare_audit WHERE action='owner.transferred'"
                            " AND workspace='acme' AND actor_id=1 AND target='3'") == 1);
    assert(app_change_member(&state, NULL, &belonging, BARE_STR("acme"), 1, false) == BARE_OK);
    expect_body(request(&app, BARE_GET, private_path, authorized, 2, NULL, 401), NULL);
    assert(number(state.db, "SELECT count(*) FROM api_tokens WHERE workspace='acme' AND user_id=1") == 0);
    assert(app_digest(app_string(member_session), belonging.digest));
    assert(app_logout(&state, NULL, &belonging) == BARE_OK);
#ifndef BARE_API_ONLY
    char cookie[90];
    snprintf(cookie, sizeof(cookie), "bare_session=%s", member_session);
    expect_body(request(&app, BARE_GET, "/", (bare_header[]){{"Cookie", cookie}}, 1, NULL, 303), NULL);
#endif
    now += 86401;
    expect_body(request(&app, BARE_GET, "/api/workspaces/acme/issues", member, 2, NULL, 401), NULL);
    bare_checkpoint checkpoint;
    assert(bare_db_checkpoint(state.db, &checkpoint) == BARE_OK);
    assert(checkpoint.frames >= 0 && checkpoint.checkpointed >= 0);
    schedule_cases(state.db);
    assert(bare_db_close(state.db) == BARE_OK);
    assert(!unlink(path) && !unlink(backup) && !rmdir(directory));
    puts("team: upgrade, failure rollback, restored snapshot, invite-only identity, scope, writes and leases pass");
    return 0;
}
