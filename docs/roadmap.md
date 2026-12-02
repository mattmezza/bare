---
description: Open v1 verification gates and proposed batteries-included modules for typical application work.
---

# What comes next

Current verified capabilities and the open credentialed lanes are in the [release notes](release.md). The following work would round out v1.

- **Verify deployment integrations.** Run each chosen Google or organization broker, SMTP relay and S3 service with the deployment's own staging credentials. The repeatable live lane already covers Dex, Mailpit and RustFS.
- **Keep multipart compatibility covered.** The browser form uses the fixed-memory multipart parser and existing disk spool. Track browser compatibility and fuzz results and re-evaluate a standalone maintained parser as candidates become available.
- **Record release evidence.** Keep benchmarks, binary builds, browser flows, deployment and clean-project tooling checks ahead of any v1 tag.

The [CRUD generator](crud.md) ships editable SQL, typed routes, browser forms and denial tests using the team starter. The [storage guide](storage.md) covers the shipped transactional webhook outbox, workspace quotas, SQLite issue search, rollout flags, and background export and retention.

## Batteries worth adding

| Capability | What it would save app authors | First practical scope |
| --- | --- | --- |
| Recurring jobs | Cleanup and digest jobs need a separate timer setup today | Move due schedules into the durable queue, with lease recovery and one key per scheduled run |
| Incoming webhooks | Integrations repeat signature checks, event parsing, retries and audit records | Typed verification and event-ID deduplication within business transactions |
| Audit events | Operators need to answer who changed a workspace or credential | Append typed actor, action and target events in the transaction that changes state |
| CSV import and export | Admin apps need an easy route from existing data | Stream data through bounded buffers, validate row contracts, and report errors by line |
| Email templates and previews | Invitations and notifications need consistent, testable HTML and text | Localized rendering, capture previews, and a shared test harness |
| Optimistic concurrency and idempotent REST writes | Retries and two-tab edits can repeat side effects or overwrite work | Resource versions or ETags and an opt-in SQLite-backed idempotency key |
| Trace export | Logs and the local console are useful while operating a single process | An optional trace and metrics adapter for downstream collection |
| Configuration and secret rotation | Operators repeatedly write validation and update procedures | A typed startup schema, a redacted effective configuration, and overlapping credential versions |
| Per-actor request rates | Teams repeat abuse controls for sign-in and external APIs | Bounded burst allowances with explicit local or shared persistence |
| Search ranking and highlighting | Content-heavy apps need previews and relevance ordering | Tenant-scoped snippets and rank-based pagination with tested ties |
| Account export and deletion | A person may have data across many workspaces and stores | Typed ownership rules, independently auditable deletion and notification jobs |
| Rollout change history | Operators need to know why a workspace entered or left a cohort | A scoped dashboard with flag audit events and expiry |
| Resumable uploads | Large transfers need to survive dropped links | An opt-in upload protocol with lease expiry, per-workspace limits and a durable cleanup job |
| Image and attachment processing | File-heavy apps need previews and quarantine | Bounded job-driven thumbnail and content inspection hooks with separately selected tools |

Keep these capabilities opt-in where they add threads, persistent state or network dependencies. The [architecture](architecture.md) and [performance guide](performance.md) describe the runtime boundaries and measurement method.
