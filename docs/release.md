# bare 0.1.0-dev local preview

The local preview delivers a C17 library, the bare project CLI, the team and API-only starter profiles, the embedded host example, and musl binaries for Linux amd64 and arm64.

## Verification

| Area | Checked locally |
| --- | --- |
| Runtime and embedding | GCC and Clang C17 builds, preparse connection ceiling, queue saturation, body and response bounds, disconnect cancellation, streaming, two independent instances, UI-thread dispatch and shutdown retry. |
| Data and API | Fresh scaffold and API-only builds, route inspection and OpenAPI, absence of HTML symbols in the API executable, populated migration upgrade, failed migration rollback, checksum validation, backup and restore. |
| Browser | Chromium sign-in and invitation, issue form validation and fragment edits, direct links and history restoration, session expiry and scoped visibility. Dev tests observed independent template and CSS publishes, a failed C build retaining service, and a successful C restart. |
| Identity and policy | Local OAuth2 Proxy 7.15.6 and Caddy 2.11.9 against a signed OIDC fixture. Covered PKCE, issuer, audience, expiry, signature, nonce, state, callback replay and forged identity headers. Application fixtures exercise invitation, account-link service, session revocation, role changes, ownership transfer and same- and cross-workspace denials through actual handlers. |
| Jobs and drivers | Atomic write and enqueue, rollback, expired lease recovery, stale acknowledgement, repeat delivery, locale capture, cache expiry and bounded blob publication. CLI worker handles mail capture. Optional adapters exercised HTTPS S3-style PUT/GET with SigV4 signing and SMTP over TLS, including untrusted CA rejection. |
| Linux artifacts | Inspected amd64, arm64 and optional amd64 network ELFs with no program interpreter or dynamic library dependencies. The non-root amd64 `scratch` image performed authenticated SQLite writes on a volume. The arm64 ELF created and updated a record as UID 65532 under QEMU. The optional amd64 app served direct HTTPS, and the non-root read-only `scratch` probes verified HTTPS and SMTPS. |

The verification workflow defines separate GCC, Clang, ASan/UBSan/fuzz, TSan, broker/TLS and native amd64/arm64 static lanes. Local execution passed GCC ASan/UBSan for the team and runtime suites and GCC TSan for the runtime and drivers. Ubuntu 24.04 Clang passed the runtime and drivers with ASan/UBSan and 10,000 fuzz inputs through the in-process JSON, form, template and request-target paths. Alpine Clang's LeakSanitizer reported the same exit-time allocation on a no-op fuzzer. The passing fuzz result uses glibc. [CI definitions](../.github/workflows/verify.yml)

## Authenticated SQLite workload

Ran 5,000 requests with eight concurrent clients against the stripped amd64 musl app on an Intel Core Ultra 5 235U. The app used two logical CPUs, four request workers, a 32-request queue and a 128-connection ceiling. SQLite ran with WAL and `synchronous=FULL` and started with 100 issues. The mix was 70% authenticated HTML fragment reads, 20% authenticated JSON lists and 10% authenticated JSON PATCH requests that update an issue and enqueue a job. Jobs stayed in SQLite during the run.

| Metric | Result |
| --- | ---: |
| Throughput | 1,978.7 requests/s |
| p50 / p95 / p99 | 3.839 / 6.325 / 7.518 ms |
| Elapsed wall time / server CPU time | 2.527 s / 1.09 s |
| Resident / peak resident memory | 6,984 / 7,048 KiB |
| HTTP and transport failures | 0 |
| Passive checkpoint after load | 536 / 536 frames, below 1 ms on the CLI timer |

This is a local HTTP loopback measurement with per-request connections and client timings. It covers the app and SQLite on one host. There is no equivalent Go workload measurement.

```sh
python3 tools/benchmark.py starters/team/build/static/app
```

## Independent skill exercise

A fresh session used the bundled skill in a clean generated team app. It added a `private_note` field visible and editable by workspace owners on drafts. The change included an ordered migration, a common service rule, projected JSON fields, escaped HTML and tests for denied roles and cross-workspace access. Tests covered native and API-only builds, live HTML and JSON, OpenAPI, populated migration and backup. The diff passed `git diff --check`.

Elapsed time was **10m34s**. The first native pass was about **6m23s** and the first API pass was about **8m04s**. No operator interventions after setup. The session opened the skill entry and feature, schema and identity recipes, then inspected the app's contracts, issue service, views, routes, migrations and tests. It also looked at the build, generated contracts, OpenAPI, and focused identity and configuration code. During live verification it found that local writes needed the matching `Origin`, and that private cache headers already come from the runtime. The recipes now cover both behaviors. The patch is relative to the isolated generated app at its rehearsal baseline `80917f6`. The patch and workload JSON accompany the local artifacts. [Bundled skill](../skills/bare/SKILL.md)

## Runtime and deployment boundaries

The reactor owns libevent sockets, timers, and streaming callbacks. Copying bounded requests before handoff lets workers use ordinary blocking C. A full queue returns 503 with `Retry-After: 1`. Admission bounds the number of connections before parsing. Receive inactivity, absolute receive, handler, send and stream deadlines are separate. The transport currently serves IPv4 HTTP/1.1 with one request per connection. A peer write-half close triggers cancellation. Errors produced by libevent before dispatch can use its HTML representation.

An embedded host keeps its app data alive until stop completes and continues to drain accepted UI callbacks when stop returns a deadline. Application work needs to honor deadlines cooperatively. SQLite writes are coordinated per open `bare_db`. Separately opened handles and processes coordinate through SQLite locks. HTTP bodies are buffered with a 64 KiB starter limit. The local blob driver streams to disk.

The default public deployment uses Caddy and a separate least-privilege process. OIDC verification sits at the broker and bare owns local identity bindings, workspace decisions and session issuance. The browser and API profiles use separate credentials. [Deployment and recovery procedures](deployment.md)

## Remaining v1 gates

- Run native arm64 image verification in CI and complete the Google and configured OIDC broker, SMTP and S3 credentialed lanes. The local broker and network fixtures supply controlled test identities and endpoints.
- Expose account linking in the browser after the provider adapter supplies a trusted fresh authentication time. The team starter already exercises linking, session rotation and link conflicts through the service and test provider.
- Extract reusable session storage from the team starter for apps that want the same session implementation independently of workspaces. The provider adapter itself has no workspace dependency.
- Finish streamed or spooled HTTP ingress for uploads and shared in-process write admission across independent handles for the same database. The starter's CRUD command currently generates contract declarations, a model and a migration draft. Feature routes and policy services are application code.

Additional database backends, enterprise identity integrations, generic host IPC, WebSocket tooling, recurring jobs and an optional platform administration console stay on the later roadmap.

## Artifacts

`tools/package.sh` assembles the source archive and the three Linux bundles under `dist/` and writes `SHA256SUMS`. Each binary archive carries its source revision, dependency metadata, notices, deployment guide, and versioned skill recipes. For the dependency update path, see [third-party notices](../third_party/NOTICE.md).
