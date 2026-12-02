---
description: Open v1 verification gates and proposed batteries-included modules for typical application work.
---

# What comes next

Current verified capabilities and the open credentialed lanes are in the [release notes](release.md). The following work would round out v1.

- **Verify deployment integrations.** Run each chosen Google or organization broker, SMTP relay and S3 service with the deployment's own staging credentials. The repeatable live lane already covers Dex, Mailpit and RustFS.
- **Keep multipart compatibility covered.** The browser form uses the fixed-memory multipart parser and existing disk spool. Track browser compatibility and fuzz results and re-evaluate a standalone maintained parser as candidates become available.
- **Record release evidence.** Keep benchmarks, binary builds, browser flows, deployment and clean-project tooling checks ahead of any v1 tag.

The team starter ships a [durable scheduler](jobs.md#run-a-recurring-job), a [transactional audit trail](operations.md#review-the-audit-trail), a [request test kit](development.md#write-a-feature-test), [deployment diagnostics](operations.md#check-a-deployment-before-startup), [localized email templates and previews](email.md), and a [webhook outbox](jobs.md#deliver-signed-webhooks-from-the-outbox). The [SQLite guide](storage.md) covers quotas, search, flags, exports and retention.

The next release also includes [conditional and retry-safe writes](write-correctness.md), [per-actor limits](rate-limits.md), [OpenTelemetry trace export](trace-export.md), [key rotation for queued invitations](secret-rotation.md), [expiring rollout overrides](rollouts.md), and [attachment review and previews](attachments.md).

## Batteries worth adding

| Capability | What it would save app authors | First practical scope |
| --- | --- | --- |
| Incoming webhooks | Payment and identity providers retry events. A resend must avoid repeating a charge's downstream effects or granting access twice. | Typed verification and event-ID deduplication within business transactions |
| CSV import and export | Teams bring spreadsheets and legacy data. A typo on row 4,000 needs a line-specific error and a predictable outcome for the other rows. | Bounded streaming, row contracts and an explicit import commit policy |
| Search ranking and highlighting | A large workspace needs the best matches first and a snippet that shows why each result matched. | Tenant-scoped snippets and rank-based pagination with tested ties |
| Account export and deletion | A person's records can span multiple workspaces, jobs and file stores. Deletion needs to respect shared records and workspace ownership. | Typed ownership rules and independently auditable export and deletion jobs |
| Resumable uploads | Users on poor connections should be able to resume a large transfer from the last committed chunk. | An opt-in protocol with lease expiry, per-workspace limits and durable cleanup |

Keep these capabilities opt-in where they add threads, persistent state or network dependencies. The [architecture](architecture.md) and [performance guide](performance.md) describe the runtime boundaries and measurement method.
