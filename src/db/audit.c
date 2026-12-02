#include "bare_audit.h"

#include <stdio.h>
#include <string.h>

const char *bare_audit_actor_name(bare_audit_actor actor)
{
    static const char *const names[] = {"operator", "user", "system"};
    return (unsigned)actor < sizeof(names) / sizeof(*names) ? names[actor] : NULL;
}

static bool label(bare_str text, bool empty)
{
    if (!text.len) return empty;
    if (!text.data || text.len > 64) return false;
    for (size_t i = 0; i < text.len; ++i) {
        char c = text.data[i];
        if (!c || !strchr("abcdefghijklmnopqrstuvwxyz0123456789-_.", c)) return false;
    }
    return true;
}

bare_status bare_audit_record(bare_tx *tx, const bare_audit_event *event)
{
    if (!tx || !event || !bare_audit_actor_name(event->actor) || event->at < 0 ||
        (event->actor == BARE_AUDIT_USER ? event->actor_id <= 0 : event->actor_id != 0) ||
        !label(event->workspace, true) || !label(event->action, false) || !label(event->target, false))
        return BARE_INVALID;
    const bare_value values[] = {bare_i64(event->at), bare_i64(event->actor), bare_i64(event->actor_id),
        bare_text(event->workspace), bare_text(event->action), bare_text(event->target)};
    return bare_tx_exec(tx, "INSERT INTO bare_audit(at,actor,actor_id,workspace,action,target)"
                            " VALUES(?1,?2,?3,?4,?5,?6)", values, 6, NULL);
}

typedef struct { bare_audit_visitor visit; void *context; } audit_reader;

static bare_status read_event(const bare_row *row, void *context)
{
    audit_reader *reader = context;
    bare_audit_event event = {.at = bare_row_get(row, 1).i64, .actor = (bare_audit_actor)bare_row_get(row, 2).i64,
        .actor_id = bare_row_get(row, 3).i64, .workspace = bare_row_get(row, 4).bytes,
        .action = bare_row_get(row, 5).bytes, .target = bare_row_get(row, 6).bytes};
    return reader->visit(bare_row_get(row, 0).i64, &event, reader->context);
}

bare_status bare_audit_read(bare_tx *tx, const bare_audit_filter *filter, bare_audit_visitor visit, void *context)
{
    if (!tx || !filter || !visit || !filter->limit || filter->limit > 100 || filter->before_id < 0 ||
        !label(filter->workspace, true) || !label(filter->action, true)) return BARE_INVALID;
    char sql[232], workspace[32] = {0}, action[32] = {0};
    bare_value values[4] = {bare_i64(filter->before_id ? filter->before_id : INT64_MAX), bare_i64((int64_t)filter->limit)};
    size_t count = 2;
    if (filter->workspace.len) {
        values[count++] = bare_text(filter->workspace);
        snprintf(workspace, sizeof(workspace), " AND workspace=?%zu", count);
    }
    if (filter->action.len) {
        values[count++] = bare_text(filter->action);
        snprintf(action, sizeof(action), " AND action=?%zu", count);
    }
    int length = snprintf(sql, sizeof(sql), "SELECT id,at,actor,actor_id,workspace,action,target"
                          " FROM bare_audit WHERE id<%s?1%s%s ORDER BY id DESC LIMIT ?2",
                          filter->before_id ? "" : "=", workspace, action);
    if (length <= 0 || (size_t)length >= sizeof(sql)) return BARE_INTERNAL;
    audit_reader reader = {visit, context};
    return bare_tx_query(tx, sql, values, count, read_event, &reader);
}
