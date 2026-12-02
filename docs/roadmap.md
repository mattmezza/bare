---
description: Open v1 verification gates and proposed batteries-included modules for typical application work.
---

# What comes next

Current verified capabilities and the open credentialed lanes are in the [release notes](release.md). The following work would round out v1.

- **Verify production integrations.** Exercise live sign-in and fresh account linking with a real provider, and run delivery against credentialed SMTP and S3 endpoints.
- **Evaluate multipart parsing.** The workspace file panel uses one raw file per request with the existing disk spool. Add native multipart forms when a maintained parser can meet the streaming limits and fit the static profile. Add a resumable protocol when an app needs it.
- **Record release evidence.** Keep benchmarks, binary builds, browser flows, deployment and clean-project tooling checks ahead of any v1 tag.

The [CRUD generator](crud.md) ships editable SQL, typed routes, browser forms and denial tests using the team starter. Review its example policy when the feature needs different permissions.

## Batteries worth adding

| Capability | What it would save app authors | First practical scope |
| --- | --- | --- |
| Scheduled jobs and retention | Cleanup and digest jobs need a separate timer setup today | Move due schedules into the durable queue, with lease recovery and one key per scheduled run |
| Incoming and outgoing webhooks | Integrations repeat signature checks, event parsing, retries and audit records | Driver-backed signed delivery, event ID deduplication and bounded retries |
| Audit events | Operators need to answer who changed a workspace or credential | Append typed actor, action and target events in the transaction that changes state |
| CSV import and export | Admin apps need an easy route from existing data | Stream data through bounded buffers, validate row contracts, and report errors by line |
| Email templates and previews | Invitations and notifications need consistent, testable HTML and text | Localized rendering, capture previews, and a shared test harness |
| Optimistic concurrency and idempotent REST writes | Retries and two-tab edits can repeat side effects or overwrite work | Resource versions or ETags and an opt-in SQLite-backed idempotency key |
| Trace export | Logs and the local console are useful while operating a single process | An optional trace and metrics adapter for downstream collection |
| Transactional outbox | Publishing events to external services can race with database commits | Typed event records with consumer cursors and at-least-once delivery |
| Configuration and secret rotation | Operators repeatedly write validation and update procedures | A typed startup schema, a redacted effective configuration, and overlapping credential versions |
| Rate limits and quotas | Teams repeat abuse controls for sign-in, storage, and external API calls | Per-actor and per-workspace limits with explicit local or shared persistence |
| SQLite search and filters | Common lists need search without a separate service | Optional FTS5 with tenant-scoped queries and stable cursors |
| Consent and retention | User exports and deletion requests touch several stores | Background export and deletion tasks with application-defined retention and audit records |
| Rollout flags | Teams need to release changes to selected workspaces | Typed per-workspace flags, stable cohorts and a traceable operator change |
| Image and attachment processing | File-heavy apps need previews and quarantine | Bounded job-driven thumbnail and content inspection hooks with separately selected tools |

Keep these capabilities opt-in where they add threads, persistent state or network dependencies. The [architecture](architecture.md) and [performance guide](performance.md) describe the runtime boundaries and measurement method.
