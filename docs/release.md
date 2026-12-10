# bare release notes

## 0.9.8

Independent embedded servers can run concurrently without racing on libevent’s debug-mode startup flag. The vendored patch preserves the libevent debug-mode API and its initialization rules. [libevent issue #777](https://github.com/libevent/libevent/issues/777) · [Upstream fix](https://github.com/libevent/libevent/pull/1839)

## 0.9.7

Email can embed PNG, JPEG, GIF, and WebP images referenced by content ID. Set `inline_parts` and `inline_count` on `bare_mail` to send images with the HTML alternative. The MIME writer preserves the original bytes and keeps the plain-text version available. [Inline images](email.md#embed-an-image-in-html-email)

The 0.9.6 tag includes the same mail API. Its scratch-image test launcher did not recognize the new SMTP probe mode, so its release archives were never published.

## 0.9.5

Use `.private_revalidate` on file and blob replies with a strong ETag to allow browser-private caching with authorization on each revalidation. Existing protected responses keep their no-store policy. Remote blob replies can answer a matching validator without fetching the stored bytes. [File replies](connections.md#send-a-download)

## 0.9.4

Serve embedded assets up to 16 MiB per representation with `bare_asset_reply()`. The HTTP server sends them from static storage. Generated responses continue to use the configured `max_response` limit. [Asset embedding](html.md#serve-css-and-scripts)

## 0.9.3

Static builds on Alpine 3.23 keep bare’s C17 and warning flags on bare targets. libevent and libcurl inherit the caller’s compiler flags, so their CMake probes can detect the POSIX functions provided by musl.

## 0.9.2

`tools/embed.py` can package templates and CSS without htmx. A separate `--assets` mode embeds a list of browser files, including manifests, fonts and icons, as a `bare_named_asset` table. The generated entries include a MIME type, ETag and gzip when compression saves space. [Asset embedding](html.md#serve-css-and-scripts)

`bare dev --watch GLOB` rebuilds when files outside the starter's watched paths change. Pass the option again to watch other project-relative globs. [Development guide](development.md)

## 0.9.1

This release carries everything listed for 0.9.0 below. The 0.9.0 tag was never published because its release smoke tests did not forward the webhook probe and collided with migration `0019_webhook_deliveries`. 0.9.1 fixes the tests and changes no library code.

## 0.9.0

A request can share one SQLite transaction between its guard, middleware and handler with `bare_request_tx()`. It commits when the response status is below 400 and rolls back otherwise, before anything is sent, and a failed commit replaces the response with the matching error. `bare_tx_i64()`, `bare_tx_text()`, `bare_tx_row()` and `bare_tx_json()` read one value, one row or a JSON array, and `bare_tx_last_insert_id()` and `bare_tx_changes()` report the latest insert and change count. `bare_tx_sqlite()` exposes the connection for SQLite APIs bare doesn't wrap, such as FTS5 or incremental blobs. bare denies transaction control through it, and read transactions reject writes made through it. `bare_db_options.committed` runs after each successful write commit, and `memory_temp` keeps temporary tables and sorts in memory. [Request transactions](storage.md#share-one-transaction-across-a-request)

Sockets can subscribe to topics with `bare_ws_subscribe()`, and any thread can publish to every subscriber with `bare_server_publish()`, or `bare_request_publish()` in a handler. The publish queue is bounded by `publish_queue` and `publish_bytes` in `bare_server_options` and returns `BARE_BUSY` when full. A socket that falls 64 KiB behind is closed with `1013`. Prometheus reports `bare_websocket_published_total` and `bare_websocket_publish_rejected_total`. Together with the commit callback, a live view can wake on each write instead of polling. [Push updates from other threads](connections.md#push-updates-from-other-threads)

Views that loop over rows can build HTML in C. `bare_html_format()` takes a printf-checked format of trusted markup and escapes every string argument. `bare_html_attr()` refuses attribute names that run script or CSS, `bare_html_url()` keeps only http, https, mailto and relative links, and `bare_html_reply()` sends the result. A failed or oversized buffer becomes a 500, never a partial page. `bare_buffer` is the growable byte buffer behind it, with a sticky failure flag and a 16 MiB ceiling. [Build HTML in C](html.md#build-html-in-c)

Contracts accept arrays of text, integers, booleans or objects with item limits, and nested objects with their own fields. JSON `null` can be accepted and is reported apart from a missing field, and errors inside objects name the path, such as `notify.mode`. A contract or nested object can ignore undeclared fields, machine routes bind URL-encoded form posts, and repeated query or form names fill arrays. A text or integer field can name an app C function with `check` for a semantic rule. JSON encoding and OpenAPI cover the same shapes. [Lists and nested objects](validation.md#accept-lists-and-nested-objects) · [Nullable fields](validation.md#tell-null-from-a-missing-field) · [Form posts](validation.md#bind-a-form-post-from-another-service) · [App checks](validation.md#add-an-app-check)

Webhooks can go to per-subscription endpoints, such as integrations that workspace admins configure. Name a `.subscription` when calling `bare_webhook_enqueue()`, and the event is stored in the `bare_webhook_deliveries` table with a body of up to 64 KiB. The worker's resolver picks the current URL, secret and signer at send time, and `bare_webhook_deliver()` posts through `bare_public_fetch()` and records delivered or failed status and attempts. Built-in signers cover bare's `Bare-Signature`, Slack's v0 scheme and a `sha256=` HMAC with your own header names. `bare_webhook_sign()` signs a synchronous request, such as a slash command, and `bare_webhook_signature_equal()` compares received signatures in constant time. [Webhook outbox](jobs.md#deliver-signed-webhooks-from-the-outbox) · [Signers](jobs.md#choose-a-signer)

Upgrade notes: contracts without the new keys generate the same C and bind as before. A machine API route now binds a URL-encoded body instead of reporting `media_type`, and OpenAPI lists that media type for it. JSON and form bodies are limited by the server's `max_body` (at most 1 MiB) instead of a fixed 64 KiB, and a text field's `max` can be up to 1 MiB. Events without a subscription still go to the operator's endpoint through `bare_webhook_send()` with the same 3,900-byte limit; `bare_webhook_event` gained two trailing fields, so existing designated initializers compile unchanged. Copy migration `0019_webhook_deliveries` into your app before using subscriptions. `bare_tx_exec()` now reports zero changes for read-only statements.

## 0.8.1

The bundled SQLite no longer keeps memory statistics. Every SQLite allocation took one process-wide mutex to update them, so request workers queued behind each other on database-heavy routes. In Super Simple Chat's benchmark at eight concurrent clients, a workspace snapshot fell from 73 to 8 ms at p50 and a roster search from 174 to 10 ms. Existing build directories keep the old object until it is rebuilt: delete `build/sqlite3.o` once, or start from a clean build.

## 0.8.0

Apps behind a reverse proxy can list its addresses in `trusted_proxies`. `bare_request_client_ip()` then returns the visitor's address for rate limits and logs, and a client can't choose its own bucket by sending `X-Forwarded-For` directly. Webhook and script routes can accept cookie-less writes without the browser Origin check. Pages that serve signed-in and signed-out visitors can make the session optional. Per-request CSP builders allow nonces and per-page sources. Embedded CSS and scripts are served with a strong ETag, gzip when the client accepts it, and immutable caching for versioned names. [Proxies](deployment.md#client-addresses-behind-a-proxy) · [Webhook routes](http.md#accept-a-webhook-or-script-write) · [Optional sessions](sessions.md#serve-signed-in-and-signed-out-visitors) · [CSP](http.md#build-a-csp-per-request) · [Assets](html.md#serve-css-and-scripts)

Job handlers and periodic tasks can run on managed worker threads inside the server process, which start and stop with it. `bare_blob_reply()` answers Range requests on S3 objects by fetching only the requested window. `bare_public_fetch()` retrieves a user-supplied URL only from public addresses, re-checks every redirect and caps the body. [Workers](jobs.md#run-workers-in-the-server-process) · [Stored objects](connections.md#send-a-stored-object) · [Public fetch](http-client.md#fetch-a-user-supplied-url)

Upgrade notes: a request with two `X-Forwarded-For` headers now gets 400. `bare_rate` keys requests by `bare_request_client_ip()`, which is the immediate peer unless `trusted_proxies` is set. `bare_security_headers` keeps headers a handler already set. The asset embedder emits `*_asset` symbols declared in `bare_files.h`.

The team starter ships editable English and German invitation and issue-change email templates. Preview the text, HTML or complete message offline. The worker uses the same renderer with the locale recorded at enqueue time. Private captures and SMTP share the MIME writer. [Email guide](email.md)

- Issue edits use strong revisions. Issue REST PATCH and DELETE require an `If-Match` tag from GET. Clients can safely retry issue POST, PATCH and DELETE with `Idempotency-Key`. Browser edits check their loaded revision and show the latest value on a conflict. [Write correctness](write-correctness.md)
- Optional limits apply after authorization by account, API credential or workspace. Use in-process counters or shared SQLite windows and inspect `Retry-After` on a 429. [Rate limits](rate-limits.md)
- Sampled HTTP requests and linked SQLite job attempts export to a dedicated OpenTelemetry Collector thread with bounded buffering. [Trace export](trace-export.md)
- Prometheus reports HTTP stage histograms, SQLite contention, throttling and durable job counts. A shared Collector recipe ingests typed JSON request and job logs with trace and span IDs. [Metrics and structured logs](observability.md)
- Workspace rollout operators can set time-limited overrides and inspect the effective cohort from the CLI or audit console. [Rollout controls](rollouts.md)
- Optional attachment review holds originals until approval. Workers can produce small private PNG previews from supported PNG and JPEG files. [Attachments](attachments.md)
- Invitation workers can continue serving queued mail while signing keys rotate. The operator command counts pending work by key version. [Secret rotation](secret-rotation.md)
- `bare_cache_remember()` caches successful reads with an explicit key, TTL and memory budget. Use `bare_cache_forget()` after committing a source change. [Caching guide](caching.md)
- `bare_http_send()` calls a configured HTTPS service using the optional network build or an injected test driver. Completed HTTP statuses are available separately from transport errors. [HTTPS client](http-client.md)
- Named routes build relative or absolute URLs from the configured app origin and escaped path and query values. The team starter verifies CSRF at dispatch for session writes and renders the hidden field with `{{{csrf_field}}}`. [Named routes](http.md#link-to-a-named-route) · [Session forms](sessions.md#protect-a-browser-write)
- Recurring jobs can coalesce due slots while the previous occurrence is active. Apply `0018_schedule_overlap` before running the starter's nightly schedule. [Job coalescing](jobs.md#keep-one-occurrence-active)

Back up the database, apply the pending migrations with `./app migrate apply`, and update REST clients to supply `If-Match` before deploying. See the [conditional edit walkthrough](write-correctness.md) and the [authenticated workload results](performance.md#conditional-write-workload).

## 0.7.1

The team starter can queue invitation email through capture mail or authenticated SMTP. The network driver accepts implicit TLS and mandatory STARTTLS. A private S3 bucket can store new workspace files. The app persists each file's backend, enforces workspace access before storage I/O and uses durable cleanup jobs for remote object deletion and interrupted uploads. [Configure drivers](deployment.md#use-smtp-and-s3-in-a-generated-app)

The starter adds recurring SQLite jobs, an operator audit trail, `bare doctor`, and reusable test fixtures with `bare demo`. Scheduling enqueues the newest due slot once across workers. Administrative actions and their audit records share the business transaction. Release binaries contain neither the fixture seeder nor the browser test identity provider. [Operations](operations.md) · [Recurring jobs](storage.md#run-a-recurring-job) · [Feature tests](issue-editor.md#test-workspace-access)

The credentialed staging lane exercises Dex sign-in and fresh account linking, Mailpit delivery of an actual invitation using STARTTLS, and RustFS file upload, access denial, scoped download, deletion and cleanup after rollback. For deployment-specific provider and mailbox checks, use the staging procedure. [Deployment verification](deployment.md#verify-live-integrations)

The released amd64 musl binary served 8,000 authenticated requests with zero failures against 20,000 SQLite issues. The mix was 70% htmx fragment reads, 20% JSON list reads and 10% writes that also enqueued a job. In one shared-desktop run with two logical CPUs, eight clients, four workers and WAL with full synchronization, it served **1,600.5 requests/s** at **4.425 / 9.093 / 12.687 ms** p50/p95/p99. The server used **2.06 CPU seconds**, and peak sampled process RSS was **7.35 MiB**. [Raw measurement and binary checksum](https://github.com/mattmezza/bare/releases/download/v0.7.1/benchmark-0.7.1.json)

## 0.6.0

The workspace file panel uses native multipart forms and the existing disk spool. The parser reads an 8 KiB window and returns request-owned file views. The binary REST path retains its raw body and range download support. Chromium checks multipart submission, binary integrity, malformed forms, authorization and deletion. [File guide](connections.md)

The starter adds SQLite full-text issue search, issue and file quotas, and stable workspace rollout flags. The outbox delivers signed issue webhooks with retry and stable delivery IDs. Data jobs produce owner-scoped NDJSON snapshots and expire archives and credentials in batches. [Storage and jobs guide](storage.md)

The live integration lane runs Dex, Mailpit and RustFS. It checks invitation sign-in, fresh linking and re-sign-in, SMTP inbox delivery, and authenticated S3 reads and writes. [Deployment verification](deployment.md#verify-live-integrations)

## 0.5.0

The workspace CRUD generator now writes editable SQLite queries, JSON routes, browser forms and a loopback test. A clean project compiles and exercises the generated feature in native and API-only builds. Chromium covers create, edit, delete, escaping, and denied writes. [CRUD walkthrough](crud.md)

The team starter exposes a file panel when storage is configured. Chromium verifies a cookie-authenticated upload and a byte-for-byte download of a 160 KiB file. The same test checks deletion rights and rejects wrong-origin and missing-CSRF requests. [Workspace file guide](connections.md#manage-files-in-the-team-starter)

A new folded mark and self-hosted Geist fonts carry through the docs, favicon and sharing card. The site includes a CRUD walkthrough and a deployment integration guide. [Documentation](index.md) · [Integration checks](deployment.md#verify-live-integrations)

## 0.4.0

Operators can list and revoke API credentials by workspace and user. Removing a member revokes their workspace tokens in the same transaction. The new migration adds an index and preserves previously issued credentials until they expire or are revoked. The documentation site adds worked guides, searchable code examples, and plain-text copies.

The static starter's peak sampled RSS fell from 9.04 MiB to 6.90 MiB in the same 20,000-issue workload. [Credential operations](deployment.md#rotate-and-revoke-an-api-credential) · [Benchmark](performance.md)

## 0.3.0

The first public release carries the MIT license and publishes ready-to-run Linux amd64, arm64, and network-enabled amd64 downloads. It adds reusable input rules, checked binders with field-level 422 responses, native typed validation and matching OpenAPI metadata. The starter applies those rules to form and JSON input, and keeps resource authorization in the issue service. [GitHub release](https://github.com/mattmezza/bare/releases/tag/v0.3.0) · [Validation guide](validation.md)

The archives were repacked to match the cleaned Git history. The executable bytes are unchanged. Verify the downloads with the checksum manifest attached to the release.

The 0.3.0 amd64 musl build completed three runs of the authenticated workload described below. Each run sent 5,000 requests from eight clients with two server CPUs, four workers, a queue of 32 and a connection ceiling of 128. SQLite used WAL and FULL synchronization. The median throughput was **1,985 requests/s**, with p50/p95/p99 of **3.753 / 6.375 / 7.809 ms**. Server CPU time was 1.09 seconds over 2.519 seconds of wall time. Resident and peak resident memory were 7,228 and 7,272 KiB. No request or transport failures occurred. The median passive checkpoint copied 536 frames in 2 ms. [Raw runs](https://github.com/mattmezza/bare/releases/download/v0.3.0/benchmark.json)

## 0.2.0-dev preview

The local preview delivers a C17 library, the bare project CLI, the team and API-only starter profiles, the embedded host example, and musl binaries for Linux amd64 and arm64. This preview adds composable middleware, WebSockets, workspace files, independent session storage, browser account linking, an operator console and a searchable documentation site.

## Verification

| Area | Checked locally |
| --- | --- |
| Runtime and embedding | GCC and Clang C17 builds, preparse connection ceiling, queue saturation, body and response bounds, disconnect cancellation, streaming, two independent instances, UI-thread dispatch and shutdown retry. Socket tests cover WebSocket negotiation, text, fragmented binary messages, ping/pong, and closure alongside ordinary requests. |
| Data and API | Fresh scaffold and API-only build, route inspection and OpenAPI, absence of HTML symbols in the API executable, populated migration upgrade, failed migration rollback, checksum validation, backup and restore. Binary REST coverage includes byte limits, pagination, tenant denials, ranges, conditional downloads and deletion. |
| Browser | Chromium sign-in and invitation, htmx validation and edits, direct navigation and history restoration, session expiry, account linking, operator access, trace redaction and refresh. Dev tests cover independent template and CSS publishes, a failed C build retaining service, and a successful C restart. |
| Identity and policy | Local OAuth2 Proxy 7.15.6 and Caddy 2.11.9 against a signed OIDC fixture. Covered PKCE, issuer, audience, expiry, signature, nonce, state, callback replay, forged assertions, stale account links and session rotation. The workspace-free session store also has a standalone fixture. The starter checks tenant scope, role changes and ownership transfer. |
| Jobs and drivers | Atomic write and enqueue, rollback, expired lease recovery, stale acknowledgement, operator retry, locale capture, cache expiry and bounded blob publication. CLI worker handles mail capture. Optional adapters exercised S3-style HTTPS PUT/GET with SigV4 signing and SMTP over TLS, including untrusted CA rejection. |
| Linux artifacts | Inspected amd64, arm64 and optional amd64 network ELFs with no program interpreter or dynamic library dependencies. The non-root amd64 `scratch` image performed authenticated SQLite writes on a volume. The arm64 ELF created and updated a record as UID 65532 under QEMU. The optional amd64 app served direct HTTPS, and the non-root read-only `scratch` probes verified HTTPS and SMTPS. |

The verification workflow defines GCC, Clang, ASan/UBSan/fuzz, TSan, broker/TLS and native amd64/arm64 static lanes. GCC ASan/UBSan passed the team and runtime suites. GCC TSan passed the runtime and driver suites. Ubuntu 24.04 Clang passed runtime and driver tests with ASan/UBSan and 10,000 fuzz inputs across JSON, forms, templates, request targets and the trusted broker claim reader. Strict MkDocs builds passed locally with repository links both disabled and pinned to a Git revision. [CI definitions](../.github/workflows/verify.yml) · [Pages workflow](../.github/workflows/docs.yml)

## Authenticated SQLite workload

Each run sent 5,000 requests with eight concurrent clients to a stripped amd64 musl app on an Intel Core Ultra 5 235U. The app used two logical CPUs, four request workers, a 32-request queue and a 128-connection ceiling. SQLite ran with WAL and `synchronous=FULL` and started with 100 issues. The mix was 70% authenticated HTML fragment reads, 20% authenticated JSON lists and 10% authenticated JSON PATCH requests that update an issue and enqueue a job. Jobs stayed in SQLite during the run. The table reports medians from three alternating runs for each preview. The optional operator trace ring was disabled.

| Metric | 0.1.0-dev | 0.2.0-dev |
| --- | ---: | ---: |
| Throughput | 2,057.9 requests/s | 2,054.2 requests/s |
| p50 / p95 / p99 | 3.609 / 6.105 / 7.543 ms | 3.661 / 6.045 / 7.410 ms |
| Elapsed wall time / server CPU time | 2.430 s / 1.10 s | 2.434 s / 1.07 s |
| Resident / peak resident memory | 6,980 / 7,080 KiB | 7,032 / 7,080 KiB |
| HTTP and transport failures | 0 | 0 |
| Passive checkpoint after load | 536 / 536 frames in 2 ms | 536 / 536 frames in 2 ms |

This measures loopback requests and SQLite on one host with per-request connections and client timings. It provides a preview-to-preview comparison. An equivalent Go workload remains unmeasured.

```sh
python3 tools/benchmark.py starters/team/build/static/app
```

## Independent skill exercise

A fresh session used the 0.1.0-dev skill in a clean generated team app. It added a `private_note` field visible and editable by workspace owners on drafts. The change included an ordered migration, a common service rule, projected JSON fields, escaped HTML and tests for denied roles and cross-workspace access. Tests covered native and API-only builds, live HTML and JSON, OpenAPI, populated migration and backup. The diff passed `git diff --check`.

Elapsed time was **10m34s**. The first native pass was about **6m23s** and the first API pass was about **8m04s**. No operator interventions after setup. The session opened the skill entry and feature, schema and identity recipes, then inspected the app's contracts, issue service, views, routes, migrations and tests. It also looked at the build, generated contracts, OpenAPI, and focused identity and configuration code. During live verification it found that local writes needed the matching `Origin`, and that private cache headers already come from the runtime. The recipes now cover both behaviors. The patch is relative to the isolated generated app at its rehearsal baseline `80917f6`. The patch and workload JSON accompany the local artifacts. [Bundled skill](../skills/bare/SKILL.md)

In the 0.2.0-dev clean scaffold, native and API-only tests, route inspection, backup and CRUD contract generation passed. An incremental `bare check` after touching `routes.c` recompiled one C file and took 0.61 seconds on the benchmark host.

## Runtime and deployment boundaries

The reactor owns libevent sockets, timers, and streaming callbacks. Copying bounded requests before handoff lets workers use ordinary blocking C. A full queue returns 503 with `Retry-After: 1`. Admission bounds the number of connections before parsing. Receive inactivity, absolute receive, handler, send and stream deadlines are separate. The transport currently serves IPv4 HTTP/1.1 with one request per connection. A peer write-half close triggers cancellation. Errors produced by libevent before dispatch can use its HTML representation.

An embedded host keeps app data alive until stop completes and continues to drain accepted UI callbacks when stop returns a deadline. Application work honors deadlines cooperatively. File-backed SQLite handles for the same inode share in-process admission, and SQLite coordinates across processes. The starter buffers ordinary bodies up to 64 KiB. Opt-in file routes spool explicitly sized raw and multipart uploads to a private directory and stream downloads with bounded buffers. WebSocket callbacks run on the reactor.

The default public deployment uses Caddy and a separate least-privilege process. OIDC verification sits at the broker and bare owns local identity bindings, workspace decisions and session issuance. The browser and API profiles use separate credentials. [Deployment and recovery procedures](deployment.md)

## Remaining v1 gates

- Verify the deployment's own Google or organization provider, relay and bucket with staging credentials. The live service lane exercises the same integration paths with Dex, Mailpit and RustFS.
- Keep the in-tree multipart form parser covered by fuzz and browser tests. Evaluate maintained standalone alternatives as part of dependency updates.

Resumable uploads, additional database backends, enterprise identity integrations and generic host IPC stay on the later roadmap.

See [the roadmap](roadmap.md) for prioritized additions and the application work they would cover.

## Artifacts

`BARE_PACKAGE_DIR=dist/0.9.4 tools/package.sh` assembles the source archive and three Linux bundles with `SHA256SUMS`. Each binary archive carries its source revision, dependency metadata, notices, deployment guide and versioned skill. For the dependency update path, see [third-party notices](../third_party/NOTICE.md).

For a new release, synchronize the version in the public header, CLI and bundled skill. Run the tests on the tagged source and push the annotated version tag. The Linux release workflow builds and smoke-tests each native target, packages the four archives and checksums, and records the originating revision. Run it with publishing off to review the bundles as workflow artifacts or enable publishing to create the GitHub release. The package step can also run locally after the static build and smoke scripts in this checkout.

```sh
gh workflow run release.yml -f tag=v0.9.4 -f publish=false
```

[Linux release workflow](../.github/workflows/release.yml) · [Published downloads](https://github.com/mattmezza/bare/releases)
