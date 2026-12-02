---
description: Open v1 verification gates and proposed batteries-included modules for typical application work.
---

# What comes next

Current verified capabilities and the open credentialed lanes are in the [release notes](release.md). The following work would round out v1.

- **Verify deployment integrations.** Run each chosen Google or organization broker, SMTP relay and S3 service with the deployment's own staging credentials. The repeatable live lane already covers Dex, Mailpit and RustFS.
- **Keep multipart compatibility covered.** The browser form uses the fixed-memory multipart parser and existing disk spool. Track browser compatibility and fuzz results and re-evaluate a standalone maintained parser as candidates become available.
- **Record release evidence.** Keep benchmarks, binary builds, browser flows, deployment and clean-project tooling checks ahead of any v1 tag.

The team starter ships a [durable scheduler](storage.md#run-a-recurring-job), a [transactional audit trail](operations.md#review-the-audit-trail), a [request test kit](development.md#write-a-feature-test), and [deployment diagnostics](operations.md#check-a-deployment-before-startup). The [storage guide](storage.md) also covers the webhook outbox, quotas, SQLite search, flags, exports and retention.

## Batteries worth adding

| Capability | What it would save app authors | First practical scope |
| --- | --- | --- |
| Incoming webhooks | Integrations repeat signature checks, event parsing, retries and audit records | Typed verification and event-ID deduplication within business transactions |
| CSV import and export | Admin apps need an easy route from existing data | Stream data through bounded buffers, validate row contracts, and report errors by line |
| Email templates and previews | Invitations and notifications need consistent, testable HTML and text | Localized rendering, capture previews, and a shared test harness |
| Optimistic concurrency and idempotent REST writes | Retries and two-tab edits can repeat side effects or overwrite work | Resource versions or ETags and an opt-in SQLite-backed idempotency key |
| Trace export | Logs and the local console are useful while operating a single process | An optional trace and metrics adapter for downstream collection |
| Secret rotation | Operators need to change credentials while queued work drains | Support overlapping credential versions and report remaining work by version |
| Per-actor request rates | Teams repeat abuse controls for sign-in and external APIs | Bounded burst allowances with explicit local or shared persistence |
| Search ranking and highlighting | Content-heavy apps need previews and relevance ordering | Tenant-scoped snippets and rank-based pagination with tested ties |
| Account export and deletion | A person may have data across many workspaces and stores | Typed ownership rules, independently auditable deletion and notification jobs |
| Rollout controls | Operators need scheduled rollouts and cohort visibility | Add override expiry and cohort inspection linked from flag audit events |
| Resumable uploads | Large transfers need to survive dropped links | An opt-in upload protocol with lease expiry, per-workspace limits and a durable cleanup job |
| Image and attachment processing | File-heavy apps need previews and quarantine | Bounded job-driven thumbnail and content inspection hooks with separately selected tools |

Keep these capabilities opt-in where they add threads, persistent state or network dependencies. The [architecture](architecture.md) and [performance guide](performance.md) describe the runtime boundaries and measurement method.
