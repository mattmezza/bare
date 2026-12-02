---
description: Open v1 verification gates and proposed batteries-included modules for typical application work.
---

# What comes next

Current verified capabilities and the open credentialed lanes are in the [release notes](release.md). The following work would round out v1.

- **Verify production integrations.** Exercise live sign-in and fresh account linking with a real provider, and run delivery against credentialed SMTP and S3 endpoints.
- **Generate more of a CRUD feature.** Produce editable routes, scoped parameterized queries, forms and denial tests from separate input, output and model contracts. Keep policy choices and transaction boundaries visible in the app.
- **Complete browser uploads.** Add a bounded multipart flow for a native form submission, from handler to browser tests. Add a resumable protocol when an app needs it.
- **Record release evidence.** Keep benchmarks, binary builds, browser flows, deployment and clean-project tooling checks ahead of any v1 tag.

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

Keep these capabilities opt-in where they add threads, persistent state or network dependencies. The [architecture](architecture.md) and [performance guide](performance.md) describe the runtime boundaries and measurement method.
