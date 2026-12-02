---
description: Prevent stale edits and duplicate REST writes with strong versions and a transactional SQLite ledger.
---

# Write correctness

The issue editor protects two different moments in a write. A **revision** says which copy the client edited. An **idempotency key** names one logical operation so the client can replay it after a timeout.

## Two people editing one issue

1. Both open the same issue. The JSON detail returns an `ETag`. The browser form includes the same revision in a hidden field.
2. The first save checks current membership, policy, and the revision in one SQLite write transaction. The row gets a new revision.
3. The second save receives 412. The browser shows the current title and a fresh form. A JSON client fetches the detail, reconciles the edit, and submits it with the new tag. A missing `If-Match` receives 428.

Use `bare_response_revision(response, revision)` on the detail response. In the write transaction, call `bare_if_match(request, current)` for a REST route or `bare_revision_match(submitted, current)` for a form. The HTTP helper accepts concrete strong tags and lists. A wildcard does not identify an observed revision. The starter creates a revision for existing rows during migration and uses SQLite triggers to replace it when an issue changes.

## Retry a REST write

Send one unique `Idempotency-Key` per intended issue create, update, or delete. On a timeout, retry with the same bytes, path, and precondition. Authentication is checked again. A replay returns the saved success and `Idempotency-Replayed: true`. The reference service scopes keys to the user and workspace for 24 hours. It returns 409 for different input under the same key or when a newer revision makes the previous response unsafe to disclose. A denied or failed mutation leaves the key available.

`bare_idempotent_write(tx, &options, execute, context, &result)` owns the lookup and recording. The application supplies the scope, fingerprint, and success bytes. The callback updates the resource and enqueues its job in the same write transaction. A rollback also rolls back the replay record. The SQLite ledger stores up to 4,096 successes with a maximum of 2 KiB per result, removes expired records when a new key arrives or retention runs, and fails closed with 503 when full. Keep response snapshots small and exercise current authorization before returning them. Use opaque random client keys and avoid placing personal data in them.

Run `bare test` and see the requests in [the issue editor guide](issue-editor.md). [Public API](../include/bare_write.h) · [Issue service](../starters/team/issues.c) · [Request and rollback tests](../starters/team/tests.c)
