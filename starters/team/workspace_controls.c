#include "audit.h"
#include "workspace_controls.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static bare_status quota_row(const bare_row *row, void *context)
{
    (void)context;
    return bare_row_get(row, 0).i64 ? BARE_OK : BARE_CONFLICT;
}

bare_status app_quota_issue(bare_tx *tx, bare_str workspace)
{
    const bare_value scope = bare_text(workspace);
    return bare_tx_query(tx,
        "SELECT CASE WHEN issues=-1 THEN 1 ELSE"
        " (SELECT count(*) FROM issues WHERE workspace=?1)<issues END"
        " FROM workspace_quotas WHERE workspace=?1", &scope, 1, quota_row, NULL);
}

bare_status app_quota_file(bare_tx *tx, bare_str workspace, int64_t bytes)
{
    const bare_value values[] = {bare_text(workspace), bare_i64(bytes)};
    return bare_tx_query(tx,
        "SELECT CASE WHEN files>=0 AND (SELECT count(*) FROM workspace_files WHERE workspace=?1)>=files"
        " THEN 0 WHEN file_bytes=-1 THEN 1 ELSE"
        " ?2<=file_bytes-COALESCE((SELECT sum(bytes) FROM workspace_files WHERE workspace=?1),0) END"
        " FROM workspace_quotas WHERE workspace=?1", values, 2, quota_row, NULL);
}

static void set_rule(bare_rollout_rule *rule, const bare_row *row, unsigned start)
{
    bare_value points = bare_row_get(row, start);
    if (points.type == BARE_NULL) return;
    rule->configured = true;
    rule->basis_points = (unsigned)points.i64;
    bare_value override = bare_row_get(row, start + 1);
    if (override.type != BARE_NULL) {
        rule->override = override.i64 ? BARE_ROLLOUT_ON : BARE_ROLLOUT_OFF;
        rule->expires_at = bare_row_get(row, start + 2).i64;
    }
}

static bare_status read_rule(const bare_row *row, void *context)
{
    set_rule(context, row, 0);
    return BARE_OK;
}

static bare_status load_rule(bare_tx *tx, bare_rollout_rule *rule)
{
    if (!app_slug(rule->subject) || !app_slug(rule->feature)) return BARE_INVALID;
    const bare_value values[] = {bare_text(rule->subject), bare_text(rule->feature)};
    return bare_tx_query(tx,
        "SELECT f.basis_points,o.enabled,o.expires_at FROM rollout_flags f"
        " LEFT JOIN workspace_flag_overrides o ON o.flag=f.name AND o.workspace=?1 WHERE f.name=?2",
        values, 2, read_rule, rule);
}

bare_status app_flag_enabled(bare_tx *tx, bare_str workspace, bare_str flag, int64_t now,
                             bool default_enabled, bool *enabled)
{
    if (!enabled) return BARE_INVALID;
    bare_rollout_rule rule = {.feature = flag, .subject = workspace, .now = now, .default_enabled = default_enabled};
    bare_status status = load_rule(tx, &rule);
    if (status != BARE_OK) return status;
    if (!rule.configured) {
        *enabled = rule.default_enabled;
    } else {
        bare_rollout_decision decision;
        status = bare_rollout_evaluate(&rule, &decision);
        if (status == BARE_OK) *enabled = decision.enabled;
    }
    return status;
}

typedef struct {
    const char *sql;
    bare_value values[4];
    size_t count;
    int64_t now;
    bare_str workspace, target;
    app_audit_action action;
} control_change;

static bare_status change_control(bare_tx *tx, void *context)
{
    control_change *change = context;
    int64_t changed;
    bare_status status = bare_tx_exec(tx, change->sql, change->values, change->count, &changed);
    return status == BARE_OK && changed ?
        app_audit(tx, change->now, 0, change->workspace, change->action, change->target) : status;
}

static bool limit_value(const char *text, int64_t max, int64_t *value)
{
    if (max == INT64_MAX && !strcmp(text, "unlimited")) {
        *value = -1;
        return true;
    }
    if (!*text || strspn(text, "0123456789") != strlen(text)) return false;
    errno = 0;
    intmax_t result = strtoimax(text, NULL, 10);
    if (errno || result > max) return false;
    *value = (int64_t)result;
    return true;
}

static bare_status quotas_show_row(const bare_row *row, void *unused)
{
    *(bool *)unused = true;
    return printf("{\"issues\":%" PRId64 ",\"files\":%" PRId64 ",\"file_bytes\":%" PRId64
                  ",\"used_issues\":%" PRId64 ",\"used_files\":%" PRId64 ",\"used_file_bytes\":%" PRId64 "}\n",
                  bare_row_get(row, 0).i64, bare_row_get(row, 1).i64, bare_row_get(row, 2).i64,
                  bare_row_get(row, 3).i64, bare_row_get(row, 4).i64, bare_row_get(row, 5).i64) < 0
        ? BARE_IO : BARE_OK;
}

static bare_status quotas_show(bare_tx *tx, void *context)
{
    bool found = false;
    bare_status status = bare_tx_query(tx,
        "SELECT COALESCE(q.issues,-1),COALESCE(q.files,-1),COALESCE(q.file_bytes,-1),"
        " (SELECT count(*) FROM issues WHERE workspace=w.slug),"
        " (SELECT count(*) FROM workspace_files WHERE workspace=w.slug),"
        " (SELECT COALESCE(sum(bytes),0) FROM workspace_files WHERE workspace=w.slug)"
        " FROM workspaces w LEFT JOIN workspace_quotas q ON q.workspace=w.slug WHERE w.slug=?1",
        context, 1, quotas_show_row, &found);
    return status == BARE_OK && !found ? BARE_NOT_FOUND : status;
}

static bare_status quota_command(app_state *app, int argc, char **argv)
{
    if (argc < 4 || !app_slug(app_string(argv[3]))) return BARE_INVALID;
    bare_value workspace = bare_text(app_string(argv[3]));
    if (argc == 4 && !strcmp(argv[2], "show"))
        return bare_db_read(app->db, NULL, quotas_show, &workspace);
    if (argc != 7 || strcmp(argv[2], "set")) return BARE_INVALID;
    int64_t issues, files, bytes;
    if (!limit_value(argv[4], INT64_MAX, &issues) || !limit_value(argv[5], INT64_MAX, &files) ||
        !limit_value(argv[6], INT64_MAX, &bytes)) return BARE_INVALID;
    control_change change = {
        .sql = "INSERT INTO workspace_quotas VALUES(?1,?2,?3,?4) ON CONFLICT(workspace)"
               " DO UPDATE SET issues=excluded.issues,files=excluded.files,file_bytes=excluded.file_bytes",
        .values = {workspace, bare_i64(issues), bare_i64(files), bare_i64(bytes)}, .count = 4,
        .now = app_now(app), .workspace = workspace.bytes, .target = workspace.bytes, .action = AUDIT_QUOTA_CHANGED,
    };
    return bare_db_write(app->db, NULL, change_control, &change);
}

static bare_status print_rule(const bare_rollout_rule *rule)
{
    bare_rollout_decision decision;
    bare_status status = bare_rollout_evaluate(rule, &decision);
    if (status != BARE_OK) return status;
    return printf("{\"workspace\":\"%.*s\",\"flag\":\"%.*s\",\"enabled\":%s,"
                  "\"source\":\"%s\",\"bucket\":%u,\"basis_points\":%u,"
                  "\"override_expires_at\":%" PRId64 ",\"override_expired\":%s}\n",
                  (int)rule->subject.len, rule->subject.data, (int)rule->feature.len, rule->feature.data,
                  decision.enabled ? "true" : "false", bare_rollout_source_name(decision.source),
                  decision.bucket, rule->basis_points, rule->expires_at,
                  decision.override_expired ? "true" : "false") < 0 ? BARE_IO : BARE_OK;
}

typedef struct { bare_rollout_rule rule; app_flag_observer observe; void *context; } cohort_observer;

static bare_status observe_cohort(const bare_row *row, void *context)
{
    const cohort_observer *query = context;
    bare_rollout_rule rule = query->rule;
    rule.subject = bare_row_get(row, 0).bytes;
    set_rule(&rule, row, 1);
    return app_slug(rule.subject) ? query->observe(&rule, query->context) : BARE_INTERNAL;
}

bare_status app_flag_cohort(bare_tx *tx, bare_rollout_rule rule, bare_str after, size_t limit,
                            app_flag_observer observe, void *context)
{
    if (!app_slug(rule.feature) || (after.len && !app_slug(after)) || !limit || limit > 100 || !observe)
        return BARE_INVALID;
    const bare_value values[] = {bare_text(rule.feature), bare_text(after), bare_i64((int64_t)limit)};
    cohort_observer query = {rule, observe, context};
    return bare_tx_query(tx,
        "SELECT w.slug,f.basis_points,o.enabled,o.expires_at FROM workspaces w"
        " LEFT JOIN rollout_flags f ON f.name=?1"
        " LEFT JOIN workspace_flag_overrides o ON o.workspace=w.slug AND o.flag=f.name"
        " WHERE w.slug>?2 ORDER BY w.slug LIMIT ?3", values, 3, observe_cohort, &query);
}

typedef struct { bare_rollout_rule rule; bare_str after; int64_t limit; } cohort_query;

static bare_status print_cohort(const bare_rollout_rule *rule, void *unused)
{
    (void)unused;
    return print_rule(rule);
}

static bare_status cohort_tx(bare_tx *tx, void *context)
{
    const cohort_query *query = context;
    return app_flag_cohort(tx, query->rule, query->after, (size_t)query->limit, print_cohort, NULL);
}

static bare_status explain_flag(bare_tx *tx, void *context)
{
    bare_rollout_rule *rule = context;
    bare_status status = load_rule(tx, rule);
    return status == BARE_OK ? print_rule(rule) : status;
}

static bare_status check_flag(bare_tx *tx, void *context)
{
    const bare_rollout_rule *rule = context;
    bool enabled;
    bare_status status = app_flag_enabled(tx, rule->subject, rule->feature, rule->now, rule->default_enabled, &enabled);
    if (status == BARE_OK) puts(enabled ? "on" : "off");
    return status;
}

static bare_status flag_command(app_state *app, int argc, char **argv)
{
    if (argc < 4 || !app_slug(app_string(argv[3]))) return BARE_INVALID;
    bare_str flag = app_string(argv[3]), workspace = argc > 4 ? app_string(argv[4]) : (bare_str){0};
    bare_rollout_rule rule = {.feature = flag, .subject = workspace, .now = app_now(app),
        .default_enabled = app_equals(flag, "issue-search")};
    if (!strcmp(argv[2], "cohort") && argc <= 6) {
        cohort_query query = {.rule = rule, .limit = 25, .after = BARE_STR("")};
        if (argc >= 5 && (!limit_value(argv[4], 100, &query.limit) || !query.limit)) return BARE_INVALID;
        if (argc == 6) {
            query.after = app_string(argv[5]);
            if (!app_slug(query.after)) return BARE_INVALID;
        }
        return bare_db_read(app->db, NULL, cohort_tx, &query);
    }
    if (argc == 5 && app_slug(workspace)) {
        if (!strcmp(argv[2], "explain")) return bare_db_read(app->db, NULL, explain_flag, &rule);
        if (!strcmp(argv[2], "check")) return bare_db_read(app->db, NULL, check_flag, &rule);
    }
    control_change change = {.values = {bare_text(flag), bare_text(workspace)}, .count = 2,
        .now = app_now(app), .target = flag, .action = AUDIT_FLAG_CHANGED};
    if (argc == 5 && !strcmp(argv[2], "set")) {
        int64_t points;
        if (!limit_value(argv[4], 10000, &points)) return BARE_INVALID;
        change.sql = "INSERT INTO rollout_flags VALUES(?1,?2) ON CONFLICT(name)"
            " DO UPDATE SET basis_points=excluded.basis_points";
        change.values[1] = bare_i64(points);
    } else if ((argc == 6 || argc == 7) && !strcmp(argv[2], "override") && app_slug(workspace)) {
        change.workspace = workspace;
        change.action = AUDIT_FLAG_OVERRIDE_CHANGED;
        if (!strcmp(argv[5], "inherit")) {
            if (argc != 6) return BARE_INVALID;
            change.sql = "DELETE FROM workspace_flag_overrides WHERE flag=?1 AND workspace=?2";
        } else {
            bool enabled = !strcmp(argv[5], "on");
            if (!enabled && strcmp(argv[5], "off")) return BARE_INVALID;
            int64_t seconds = 3600;
            if (argc == 7 && (!limit_value(argv[6], 604800, &seconds) || !seconds)) return BARE_INVALID;
            if (change.now < 0 || change.now > INT64_MAX - seconds) return BARE_INVALID;
            change.sql = "INSERT INTO workspace_flag_overrides(flag,workspace,enabled,expires_at) VALUES(?1,?2,?3,?4)"
                " ON CONFLICT(workspace,flag) DO UPDATE SET enabled=excluded.enabled,expires_at=excluded.expires_at";
            change.values[2] = bare_i64(enabled);
            change.values[3] = bare_i64(change.now + seconds);
            change.count = 4;
        }
    } else return BARE_INVALID;
    return bare_db_write(app->db, NULL, change_control, &change);
}

bare_status app_workspace_controls(app_state *app, int argc, char **argv)
{
    return !strcmp(argv[1], "quotas") ? quota_command(app, argc, argv) : flag_command(app, argc, argv);
}
