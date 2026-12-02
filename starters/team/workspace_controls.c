#include "audit.h"
#include "workspace_controls.h"

#include <errno.h>
#include <inttypes.h>
#include <openssl/evp.h>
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

typedef struct {
    int64_t basis_points;
    int override;
} flag_rule;

static bare_status read_rule(const bare_row *row, void *context)
{
    flag_rule *rule = context;
    rule->basis_points = bare_row_get(row, 0).i64;
    rule->override = (int)bare_row_get(row, 1).i64;
    return BARE_OK;
}

bare_status app_flag_enabled(bare_tx *tx, bare_str workspace, bare_str flag,
                             bool default_enabled, bool *enabled)
{
    if (!enabled || !app_slug(workspace) || !app_slug(flag)) return BARE_INVALID;
    const bare_value values[] = {bare_text(workspace), bare_text(flag)};
    flag_rule rule = {.basis_points = default_enabled ? 10000 : 0, .override = -1};
    bare_status status = bare_tx_query(tx,
        "SELECT f.basis_points,COALESCE(o.enabled,-1) FROM rollout_flags f"
        " LEFT JOIN workspace_flag_overrides o ON o.flag=f.name AND o.workspace=?1 WHERE f.name=?2",
        values, 2, read_rule, &rule);
    if (status != BARE_OK) return status;
    if (rule.override >= 0 || rule.basis_points == 0 || rule.basis_points == 10000) {
        *enabled = rule.override >= 0 ? rule.override != 0 : rule.basis_points == 10000;
        return BARE_OK;
    }
    char key[81];
    memcpy(key, flag.data, flag.len);
    key[flag.len] = '/';
    memcpy(key + flag.len + 1, workspace.data, workspace.len);
    unsigned char hash[32];
    size_t size;
    if (EVP_Q_digest(NULL, "SHA256", NULL, key, flag.len + 1 + workspace.len, hash, &size) != 1 ||
        size != sizeof(hash)) return BARE_INTERNAL;
    uint32_t value = ((uint32_t)hash[0] << 24) | ((uint32_t)hash[1] << 16) |
                     ((uint32_t)hash[2] << 8) | hash[3];
    *enabled = (uint64_t)value * 10000 / (UINT64_C(1) << 32) < (uint64_t)rule.basis_points;
    return BARE_OK;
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

typedef struct { bare_str flag, workspace; bool enabled; } flag_check;

static bare_status check_flag(bare_tx *tx, void *context)
{
    flag_check *check = context;
    return app_flag_enabled(tx, check->workspace, check->flag, app_equals(check->flag, "issue-search"),
                            &check->enabled);
}

static bare_status flag_command(app_state *app, int argc, char **argv)
{
    if (argc < 5 || !app_slug(app_string(argv[3]))) return BARE_INVALID;
    bare_str flag = app_string(argv[3]), workspace = app_string(argv[4]);
    control_change change = {.values = {bare_text(flag), bare_text(workspace)}, .count = 2,
        .now = app_now(app), .target = flag, .action = AUDIT_FLAG_CHANGED};
    if (argc == 5 && !strcmp(argv[2], "set")) {
        int64_t points;
        if (!limit_value(argv[4], 10000, &points)) return BARE_INVALID;
        change.sql = "INSERT INTO rollout_flags VALUES(?1,?2) ON CONFLICT(name)"
            " DO UPDATE SET basis_points=excluded.basis_points";
        change.values[1] = bare_i64(points);
    } else if (argc == 6 && !strcmp(argv[2], "override") && app_slug(workspace)) {
        change.workspace = workspace;
        change.action = AUDIT_FLAG_OVERRIDE_CHANGED;
        if (!strcmp(argv[5], "inherit")) {
            change.sql = "DELETE FROM workspace_flag_overrides WHERE flag=?1 AND workspace=?2";
        } else {
            bool enabled = !strcmp(argv[5], "on");
            if (!enabled && strcmp(argv[5], "off")) return BARE_INVALID;
            change.sql = "INSERT INTO workspace_flag_overrides(flag,workspace,enabled) VALUES(?1,?2,?3)"
                " ON CONFLICT(workspace,flag) DO UPDATE SET enabled=excluded.enabled";
            change.values[2] = bare_i64(enabled);
            change.count = 3;
        }
    } else if (argc == 5 && !strcmp(argv[2], "check") && app_slug(workspace)) {
        flag_check check = {.flag = flag, .workspace = workspace};
        bare_status status = bare_db_read(app->db, NULL, check_flag, &check);
        if (status == BARE_OK) puts(check.enabled ? "on" : "off");
        return status;
    } else return BARE_INVALID;
    return bare_db_write(app->db, NULL, change_control, &change);
}

bare_status app_workspace_controls(app_state *app, int argc, char **argv)
{
    return !strcmp(argv[1], "quotas") ? quota_command(app, argc, argv) : flag_command(app, argc, argv);
}
