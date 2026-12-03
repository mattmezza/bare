---
description: Prevent stale edits and duplicate REST writes with strong versions and a transactional SQLite ledger.
---

# Write correctness

Use a revision to prevent one person's edit from silently replacing another's. Use an idempotency key to let a client retry a write after losing its response.

## Reject a stale edit

Set the current revision on a detail response with `bare_response_revision(response, revision)`. The client sends that ETag back as `If-Match`. Inside the update transaction, first check current access and load the row. Then compare the submitted revision to the current one.

```c
bare_status status = bare_if_match(request, current_revision);
if (status != BARE_OK) {
    return status;
}
/* Update the authorized row and give it a new revision. */
```

Return that status from the transaction and use `bare_error()` in the handler. A missing tag returns 428. A stale tag returns 412 so the client can reload and reconcile. Revisions are app-generated strings of 32 lowercase hex digits. For a browser form, include a hidden revision field and compare it with `bare_revision_match(submitted, current)` at the same point.

<div id="two-people-editing-one-issue" aria-hidden="true"></div>

## Retry a REST write

Send one unique `Idempotency-Key` for each logical operation. After a timeout, retry with the same key, path, body and precondition. Recheck current authorization before returning a stored response.

```c
unsigned char fingerprint[BARE_FINGERPRINT_BYTES];
bare_status status = bare_write_fingerprint(request, fingerprint);
if (status != BARE_OK) return status;

return bare_idempotent_write(tx, &(bare_idempotency){
    .scope = principal_scope,
    .key = bare_request_header(request, "Idempotency-Key"),
    .fingerprint = fingerprint,
    .now = now,
    .ttl_seconds = 86400,
}, save_change, context, result);
```

The app provides a trusted `principal_scope`, for example a tenant and user pair. `save_change` is your transaction callback. It performs the update and fills the result bytes. The ledger records the result in the same transaction, so a rollback also rolls back the replay record. A successful replay sets `.replayed` on the result without calling `save_change` again. Reusing a live key for different input returns a conflict. Keep responses small. The ledger holds up to 4,096 results of at most 2 KiB each and rejects new entries when full.

[Public API](../include/bare_write.h) · [Try competing edits and retries](issue-editor.md#send-an-edit)
