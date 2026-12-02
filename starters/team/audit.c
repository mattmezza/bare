#include "audit.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

bare_status app_audit(bare_tx *tx, int64_t now, int64_t actor, bare_str workspace,
                      app_audit_action action, bare_str target)
{
    static const char *const names[] = {
        [AUDIT_WORKSPACE_CREATED] = "workspace.created", [AUDIT_INVITATION_CREATED] = "invitation.created",
        [AUDIT_INVITATION_ACCEPTED] = "invitation.accepted", [AUDIT_IDENTITY_LINKED] = "identity.linked",
        [AUDIT_MEMBER_REMOVED] = "member.removed", [AUDIT_OWNER_TRANSFERRED] = "owner.transferred",
        [AUDIT_TOKEN_ISSUED] = "token.issued", [AUDIT_TOKEN_REVOKED] = "token.revoked",
        [AUDIT_QUOTA_CHANGED] = "quota.changed", [AUDIT_FLAG_CHANGED] = "flag.changed",
        [AUDIT_FLAG_OVERRIDE_CHANGED] = "flag.override-changed", [AUDIT_OPERATOR_GRANTED] = "operator.granted",
        [AUDIT_OPERATOR_REVOKED] = "operator.revoked", [AUDIT_JOB_RETRIED] = "job.retried",
        [AUDIT_ATTACHMENT_APPROVED] = "attachment.approved", [AUDIT_ATTACHMENT_REJECTED] = "attachment.rejected",
    };
    if ((unsigned)action >= sizeof(names) / sizeof(*names)) return BARE_INVALID;
    const bare_audit_event event = {.at = now, .actor_id = actor,
        .actor = actor ? BARE_AUDIT_USER : BARE_AUDIT_OPERATOR, .workspace = workspace,
        .action = {names[action], strlen(names[action])}, .target = target};
    return bare_audit_record(tx, &event);
}

bare_status app_audit_id(bare_tx *tx, int64_t now, int64_t actor, bare_str workspace,
                         app_audit_action action, int64_t target)
{
    char text[24];
    int size = snprintf(text, sizeof(text), "%" PRId64, target);
    return size > 0 ? app_audit(tx, now, actor, workspace, action, (bare_str){text, (size_t)size}) : BARE_INVALID;
}

static bare_status print_event(int64_t id, const bare_audit_event *event, void *context)
{
    (void)context;
    return printf("%" PRId64 "\t%" PRId64 "\t%s\t%" PRId64 "\t%.*s\t%.*s\t%.*s\n", id, event->at,
        bare_audit_actor_name(event->actor), event->actor_id, (int)event->workspace.len, event->workspace.data,
        (int)event->action.len, event->action.data, (int)event->target.len, event->target.data) < 0 ? BARE_IO : BARE_OK;
}

bare_status app_audit_print(bare_tx *tx, void *filter)
{
    return bare_audit_read(tx, filter, print_event, NULL);
}
