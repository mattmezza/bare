#ifndef BARE_AUDIT_H
#define BARE_AUDIT_H
#include "bare_db.h"

typedef enum { BARE_AUDIT_OPERATOR, BARE_AUDIT_USER, BARE_AUDIT_SYSTEM } bare_audit_actor;
typedef struct {
    int64_t at, actor_id;
    bare_audit_actor actor;
    bare_str workspace, action, target;
} bare_audit_event;

typedef struct {
    bare_str workspace, action; /* Optional exact filters. */
    int64_t before_id;         /* Zero starts at the latest event. */
    size_t limit;              /* 1–100. */
} bare_audit_filter;

typedef bare_status (*bare_audit_visitor)(int64_t id, const bare_audit_event *, void *);

/* The app installs the audit schema from the starter migration. Record using
 * the transaction that changes the business state. Fields are copied during
 * the call. Use stable labels and public object identifiers for these fields.
 * A user needs a positive actor ID. Operator and system use zero. */
bare_status bare_audit_record(bare_tx *, const bare_audit_event *);
/* Newest first. The visitor runs synchronously on the transaction owner.
 * All event views expire when the visitor returns. The caller authorizes read
 * access and chooses whether to retain or redact historical records. */
bare_status bare_audit_read(bare_tx *, const bare_audit_filter *, bare_audit_visitor, void *);
const char *bare_audit_actor_name(bare_audit_actor);
#endif
