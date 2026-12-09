---
description: Open v1 verification gates and proposed batteries-included modules for typical application work.
---

# What comes next

Current verified capabilities and the open credentialed lanes are in the [release notes](release.md). The following work would round out v1.

- **Verify deployment integrations.** Run each chosen Google or organization broker, SMTP relay and S3 service with the deployment's own staging credentials. The repeatable live lane already covers Dex, Mailpit and RustFS.
- **Keep multipart compatibility covered.** The browser form uses the fixed-memory multipart parser and existing disk spool. Track browser compatibility and fuzz results and re-evaluate a standalone maintained parser as candidates become available.
- **Record release evidence.** Keep benchmarks, binary builds, browser flows, deployment and clean-project tooling checks ahead of any v1 tag.

The team starter ships a [durable scheduler](jobs.md#run-a-recurring-job), a [transactional audit trail](operations.md#review-the-audit-trail), a [request test kit](issue-editor.md#test-workspace-access), [deployment diagnostics](operations.md#check-a-deployment-before-startup), [localized email templates and previews](email.md), and a [webhook outbox](jobs.md#deliver-signed-webhooks-from-the-outbox). The [team starter walkthrough](team-operations.md) covers quotas, search, flags, exports and retention.

Release 0.8.0 also added [conditional and retry-safe writes](write-correctness.md), [per-actor limits](rate-limits.md), [OpenTelemetry trace export](trace-export.md), [key rotation for queued invitations](secret-rotation.md), [expiring rollout overrides](rollouts.md), and [attachment review and previews](attachments.md).

## Batteries worth adding

| Capability | What it would save app authors | First practical scope |
| --- | --- | --- |
| Incoming webhooks | Payment and identity providers retry events. A resend must avoid repeating a charge's downstream effects or granting access twice. | Typed verification and event-ID deduplication within business transactions |
| CSV import and export | Teams bring spreadsheets and legacy data. A typo on row 4,000 needs a line-specific error and a predictable outcome for the other rows. | Bounded streaming, row contracts and an explicit import commit policy |
| Search ranking and highlighting | A large workspace needs the best matches first and a snippet that shows why each result matched. | Tenant-scoped snippets and rank-based pagination with tested ties |
| Account export and deletion | A person's records can span multiple workspaces, jobs and file stores. Deletion needs to respect shared records and workspace ownership. | Typed ownership rules and independently auditable export and deletion jobs |
| Resumable uploads | Users on poor connections should be able to resume a large transfer from the last committed chunk. | An opt-in protocol with lease expiry, per-workspace limits and durable cleanup |
| Pooled SQLite helpers | Apps write their own binder for one-value and one-row reads, last insert IDs and change counts, and open a second connection in the handler after the guard's. | One-value and one-row helpers, last insert ID, a raw-handle escape hatch, and one request-scoped connection shared by guard and handler |
| Template sections or a safe HTML builder | Server-rendered lists fall back to hand-written buffer writes, and each one must remember to escape. | Mustache-style sections and inverted sections, or typed `text`, `attr` and scheme-checked `url` writers |
| Richer contracts | Handlers with array or nested JSON input, form-urlencoded webhooks or nullable fields parse by hand outside the contract. | Arrays, nested objects, form-urlencoded binding and nullable fields with the same 422 errors and OpenAPI output |
| WebSocket topics | Live updates need app-side mailboxes and polling to reach sockets owned by the event loop. | Thread-safe publish to a socket or topic, subscriptions, and an optional commit hook that wakes subscribers |
| Webhook outbox per subscription | Apps with per-integration endpoints, payloads over the current limit or provider-specific signatures keep their own delivery table. | Endpoint, secret and signer per event, and payloads around 64 KB stored in a side table |

## Ideas to revisit when an app needs them

| Idea | Start with what already works | What would justify a battery |
| --- | --- | --- |
| Durable workflows and domain listeners | Enlist jobs and webhook deliveries in the write transaction. Use explicit C calls for synchronous reactions. | Several apps need durable multi-step progress, or the same domain event needs independent durable consumers. |
| Signed links | Generate named URLs and keep sensitive invitations single-use in SQLite. | Public downloads or email actions need scoped expiring links with a clear revocation model. |
| Session flash and additional cookie options | Store durable preferences in app records and render validation or confirmation in the same response. | Several flows need one-time state across redirects, or an app needs narrowly scoped cookie attributes. |
| Error presentation and page metadata | Use the existing error envelope, custom HTML error handler and layout slots. | Add a small recipe for shared titles, canonical URLs and page metadata. Revisit helpers when templates repeat the same work across apps. |
| Local calendar schedules | Use fixed UTC slots and an injected clock. | A job must follow a named time zone, including an explicit rule for skipped or repeated daylight-saving times. |
| Sampling, string and URL utilities | Use stable rollout cohorts, trace sampling, string views and typed escaping. | A repeated application need calls for one narrow helper with clear ownership, Unicode or probability semantics. |
| Multichannel notifications | Render localized email and deliver through durable SMTP or capture drivers. | An app needs delivery preferences and deduplication across email, in-app or another channel. |

Keep these capabilities opt-in where they add threads, persistent state or network dependencies. The [architecture](architecture.md) and [performance guide](performance.md) describe the runtime boundaries and measurement method.
