#ifndef APP_AUDIT_H
#define APP_AUDIT_H
#include "bare_audit.h"

typedef enum {
    AUDIT_WORKSPACE_CREATED, AUDIT_INVITATION_CREATED, AUDIT_INVITATION_ACCEPTED, AUDIT_IDENTITY_LINKED,
    AUDIT_MEMBER_REMOVED, AUDIT_OWNER_TRANSFERRED, AUDIT_TOKEN_ISSUED, AUDIT_TOKEN_REVOKED,
    AUDIT_QUOTA_CHANGED, AUDIT_FLAG_CHANGED, AUDIT_FLAG_OVERRIDE_CHANGED,
    AUDIT_OPERATOR_GRANTED, AUDIT_OPERATOR_REVOKED, AUDIT_JOB_RETRIED,
    AUDIT_ATTACHMENT_APPROVED, AUDIT_ATTACHMENT_REJECTED
} app_audit_action;

/* Actor zero represents the trusted local operator. Targets use public identifiers. */
bare_status app_audit(bare_tx *, int64_t now, int64_t actor, bare_str workspace, app_audit_action, bare_str target);
bare_status app_audit_id(bare_tx *, int64_t now, int64_t actor, bare_str workspace, app_audit_action, int64_t target);
bare_status app_audit_print(bare_tx *, void *filter);
#endif
