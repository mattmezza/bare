# bare

![bare. Build web apps in C. SQLite, htmx and native embedding.](docs/assets/bare-banner.webp)

**Build and embed web applications in C.** bare is a Linux-first C17 framework for teams that want SQLite, typed HTTP APIs, server-rendered HTML, and a release that can ship as one executable. The `bare` command scaffolds and builds projects. `libbare` is the C library. Your project compiles to an executable named `app`.

The 0.6.0 static team starter stayed below 8 MiB peak RSS in an 8,000-request authenticated htmx and JSON run with 20,000 seeded issues and SQLite WAL with full synchronization. [Benchmark and raw results](docs/performance.md)

[Download bare](https://github.com/mattmezza/bare/releases/latest) · [Searchable documentation](https://matteo.merola.co/bare/) · [Design and C17](docs/architecture.md) · [Release notes and verification](docs/release.md) · [MIT license](LICENSE)

## Contents

- [Try the prebuilt app](#try-the-prebuilt-app)
- [Build and scaffold a project](#build-and-scaffold-a-project)
- [Write a route](#write-a-route)
- [Validate input with contracts](#validate-input-with-contracts)
- [Work on a feature](#work-on-a-feature)
- [Use the team starter](#use-the-team-starter)
- [Store data and run jobs](#store-data-and-run-jobs)
- [Embed bare in a native host](#embed-bare-in-a-native-host)
- [Deploy and operate](#deploy-and-operate)
- [Test, build and release](#test-build-and-release)
- [Repository map](#repository-map)

## Try the prebuilt app

Download the Linux bundle for the target machine. These musl builds include SQLite, templates, compiled Tailwind CSS, htmx and migrations. Each archive also includes the framework source and project CLI for building your own application.

| Download | Use it for |
| --- | --- |
| [Linux amd64](https://github.com/mattmezza/bare/releases/download/v0.7.1/bare-0.7.1-linux-amd64.tar.gz) | x86-64 hosts, with HTTPS termination at Caddy |
| [Linux arm64](https://github.com/mattmezza/bare/releases/download/v0.7.1/bare-0.7.1-linux-arm64.tar.gz) | AArch64 hosts, with HTTPS termination at Caddy |
| [Linux amd64 with TLS and network drivers](https://github.com/mattmezza/bare/releases/download/v0.7.1/bare-0.7.1-linux-amd64-network.tar.gz) | Direct HTTPS and optional HTTPS/S3 and SMTP drivers |
| [Source archive](https://github.com/mattmezza/bare/releases/download/v0.7.1/bare-0.7.1-source.tar.gz) | The complete tagged framework source |
| [SHA256SUMS](https://github.com/mattmezza/bare/releases/download/v0.7.1/SHA256SUMS) | Verify the downloaded archives |

After downloading the matching archive and `SHA256SUMS`, check the selected file. These commands use amd64.

```sh
sha256sum --check --ignore-missing SHA256SUMS
tar -xzf bare-0.7.1-linux-amd64.tar.gz
cd bare-0.7.1-linux-amd64

install -d -m 700 data
export BARE_DB="$PWD/data/demo.db"
./app version --json
./app migrate apply
./app bootstrap demo Demo https://example.test operator operator@example.test
./app serve
```

Open <http://127.0.0.1:8080/health/ready>. The example creates the first user in a new local database. Use the same database in another terminal to issue a short-lived workspace token, create an issue, and request a list.

```sh
export BARE_DB="$PWD/data/demo.db"
token=$(./app token demo 1)
origin=http://127.0.0.1:8080
api="$origin/api/workspaces/demo/issues"

curl -fsS -H "Authorization: Bearer $token" -H "Origin: $origin" \
  -H 'Content-Type: application/json' \
  -d '{"issue_id":"first","title":"Ship a C web app"}' "$api"

curl -fsS -H "Authorization: Bearer $token" "$api?limit=10"
```

The loopback profile checks the matching `Origin` on writes. The bearer walkthrough needs no identity-provider credentials. Browser sign-in uses the configured OIDC broker and the starter's invitation or bootstrap records. [Identity setup](docs/deployment.md#caddy-and-broker)

## Build and scaffold a project

Use a C17 compiler (GCC or Clang), GNU Make 4.3+, CMake, Python 3.12+, `patch`, binutils, `pkg-config` and OpenSSL 3 development files. The browser build also uses Node.js and npm for Tailwind v4. The first build fetches pinned, checksum-verified dependencies.

```sh
git clone https://github.com/mattmezza/bare.git
cd bare
make -j4 test
export PATH="$PWD/build:$PATH"

bare new issues --starter team
cd issues
bare check
bare test
./build/app migrate plan
./build/app migrate apply
bare dev
```

Open `/health/ready` at the address `bare dev` prints. The quick start walks through bootstrapping a workspace and sending your first authenticated request. For browser sign-in, configure an identity broker and then open `/sign-in`. Use `bare test --profile api` to build and test without HTML or browser assets. Its executable is `build/api/app`. The API profile supports the same migration, worker and version commands. [Quick start](docs/quickstart.md) · [Sessions and CSRF](docs/sessions.md)

For a persistent CLI, symlink `tools/bare.py` from the framework directory into a directory on your `PATH`, such as `~/.local/bin/bare`. The CLI uses the source tree alongside it. Generated projects remember that location in their Makefile, and `BARE_HOME` overrides it after relocation. The prebuilt archive includes the same CLI at `tools/bare.py`.

## Write a route

The route states its method, path, access mode and input contract. A JSON route also declares its output contract. Keep authorization that depends on a resource in the application service, where both HTTP and native callers use it.

```c
static const bare_route route = {
    .method = BARE_GET,
    .path = "/api/workspaces/{workspace_id}/issues/{issue_id}",
    .access = BARE_API_TOKEN,
    .api = true,
    .input = &issue_show_input_spec,
    .output = &issue_output_spec,
    .handler = issues_api_show,
};
```

Startup rejects conflicting patterns and routes with missing access declarations. Named path parameters feed generated binders. HEAD falls back to GET with the body suppressed, and OPTIONS and 405 advertise allowed methods. The starter publishes `/openapi.json`. Inspect the registered routes and schemas from the project root.

```sh
bare explain route GET '/api/workspaces/{workspace_id}/issues/{issue_id}' --json
./build/app openapi
```

Use `bare_layer` for application-wide or route-specific middleware. Built-in helpers provide security headers, exact-origin CORS and bounded rate limiting. The reactor manages sockets, deadlines and streaming. Ordinary handlers run on a bounded thread pool and can use SQLite directly through the database API. Overload returns 503 with `Retry-After: 1`. [Route source](starters/team/routes.c) · [Middleware and HTTP](docs/http.md) · [Per-actor rate limits](docs/rate-limits.md)

Name a route and call `bare_url_for()` to build escaped links, redirects or absolute URLs for mail. The team starter checks CSRF on session and workspace writes before handlers run. Use `{{{csrf_field}}}` inside an HTML form. [Named routes](docs/http.md#link-to-a-named-route) · [Protect a browser write](docs/sessions.md#protect-a-browser-write)

Use `bare_http_send()` to call a configured HTTPS provider, then inspect the upstream status separately from transport errors. The optional network profile provides the libcurl driver, and app tests can inject a local fixture. Run `make http-client-example` to try the API. [HTTPS client guide](docs/http-client.md)

## Validate input with contracts

An input contract says what a caller can send and where each field comes from. For example, take the workspace ID from the URL, accept an optional list limit from the query string, and ensure the limit is between 1 and 50. You write that once in `contracts.json`, then build. The generated binder reads these values into a C struct or reports the invalid fields. A separate response contract lists the fields clients may see.

```json
{
  "issue_list_input": {
    "kind": "input",
    "fields": {
      "workspace_id": {"type": "text", "source": "path", "max": 40, "format": "slug"},
      "limit": {"type": "i64", "source": "query", "required": false, "min": 1, "max": 50},
      "sort": {"type": "text", "source": "query", "required": false, "max": 8, "choices": ["slug", "-slug"]}
    }
  }
}
```

Use `text`, signed `i64` and `bool`. Text supports UTF-8 byte bounds, `nonblank`, simple slug and email formats, and exact choices. Integers support inclusive bounds. Optional fields generate `has_<field>`, so an omitted boolean and explicit `false` remain distinct. Binding rejects unknown and duplicate keys, wrong scalar types, nested JSON, and invalid form encodings.

On an issue edit, omitting `private` leaves its value alone. Sending `"private": false` asks to change it. Sending `"private": 0` yields 422. After binding accepts an edit, the shared service checks whether the actor can make the requested change. OpenAPI describes the registered transport contract. [Build an issue editor](docs/issue-editor.md)

```c
issue_update_json input;
bare_validation errors;
bare_status status = issue_update_json_bind_checked(request, &input, &errors);
if (status == BARE_BAD_INPUT) {
    return bare_validation_error(request, &errors);
}
if (status != BARE_OK) {
    return bare_error(request, status);
}
/* Pass input to the issue service. */
```

The 422 response contains up to 32 entries with a declared field name, input source and stable code. For example, an invalid title can yield `{"field":"title","source":"body","code":"blank"}`. Use `issue_update_json_bind()` for status-only binding, or `issue_update_json_validate()` when a native caller already has a typed record. In an HTML handler, use the code to choose a localized message and re-render the form or its htmx fragment. Keep cross-field rules and resource permissions in the service. [Validation guide](docs/validation.md) · [Working handler](starters/team/api.c) · [Public API](include/bare_contract.h)

## Work on a feature

A generated team project contains editable routes, contracts, issue services, templates and tests. The build writes generated C to `build/`. Run `bare check` after changing a contract for stale-code, route and OpenAPI checks. Use `bare demo` to seed a two-workspace database for manual testing. `bare test` uses a private fixture that exercises real dispatch with replaceable credentials, time and capture mail.

- Start a CRUD feature with `bare generate crud issue_label --field label:text:80`. It creates editable JSON routes, SQLite queries, HTML forms, authorization tests and a draft migration. Review the policy, register the routes and apply the ordered migration using the [CRUD guide](docs/crud.md).
- Draft an additive change with `bare schema diff old-model.json features/issue_label/model.json`. Review the SQL before adding it to the ordered migrations.
- Use `bare dev` for the edit loop. Template and CSS changes publish independently. A passing C rebuild restarts the child. Failed builds leave the previous version serving. Reloads use same-origin SSE on development builds.
- Render pages with the template layout, includes and named fragments. Slots escape text by default. Keep trusted markup explicit. Use the htmx helpers for history restoration, partial updates, redirects and `Vary`.
- Use the bundled skill at `.agents/skills/bare/` in a generated project. In an existing bare app, run `bare skill install` from its root. The framework and archives also carry the original recipes in `skills/bare/`.

[Development guide](docs/development.md) · [Route and CRUD recipe](skills/bare/references/feature.md) · [Bundled skill](skills/bare/SKILL.md)

## Use the team starter

The team starter demonstrates how to build an invite-only application, with editable workspace and issue screens and matching REST endpoints.

| Capability | How it works |
| --- | --- |
| Browser identity | Caddy and an OIDC broker verify the provider flow. The app binds identities by issuer and subject, issues revocable sessions and protects browser writes with CSRF and origin checks. |
| API identity | `app token WORKSPACE USER_ID` issues a workspace bearer credential with a 24-hour lifetime. Use `app tokens list WORKSPACE USER_ID` to find an active token ID and `app tokens revoke WORKSPACE USER_ID TOKEN_ID` to revoke it. The API re-reads current membership. |
| Workspaces | Bootstrap the first owner with `app bootstrap SLUG NAME ISSUER SUBJECT EMAIL`. Issue a one-time invitation with `app invite WORKSPACE EMAIL member` or from the workspace settings screen. Settings include member removal and ownership transfer. |
| Resource policies | The issue service checks actor, action, workspace and row state. Lists apply visibility before pagination. Updates check current membership and permissions in the same transaction. |
| Issue writes | GET returns the current ETag. Send it as `If-Match` on PATCH and DELETE. Use `Idempotency-Key` on POST, PATCH or DELETE to retry safely. The browser form tracks the revision it loaded. |
| Actor limits | Set `BARE_ACTOR_REQUESTS` to enable a bounded limit after authentication. Select account, credential or workspace scope and opt into a shared SQLite limit when multiple app processes use the same database. |
| Files | Start with `BARE_FILE_DIR` pointing to an existing private directory. Use workspace-scoped binary PUT, metadata GET/list, download and DELETE. Uploads spool to disk and the starter accepts one file per request up to 8 MiB. Downloads support HEAD, a single range and ETag conditions. Private S3 storage, attachment review and small PNG previews are opt-in. |
| WebSockets and SSE | Upgrade a guarded GET route with `bare_websocket()`. Use bounded reactor callbacks for text and binary messages. Use SSE for one-way events that can wait without holding a request worker. |
| Operator console | Start with `BARE_ADMIN=1`, grant an existing user via `app admin grant USER_ID`, and visit `/admin`. Inspect recent request timings, saturation, job attempts, recurring schedules, the audit trail and rollout cohorts. Retry terminal job failures from the authenticated UI. |

![bare operator console showing request timing, saturation and jobs](docs/assets/operator-console.png)

[Identity and deployment](docs/deployment.md) · [Conditional edits and retries](docs/write-correctness.md) · [Attachment review and previews](docs/attachments.md) · [File and WebSocket examples](docs/connections.md) · [Operator console and diagnostics](docs/operations.md)

## Store data and run jobs

bare uses prepared SQLite statements with bound parameters, foreign keys, WAL on local storage and `synchronous=FULL` for durability. The database API gives a connection to a transaction, bounds busy waits and coordinates local writers. Use `bare_db_read()` and `bare_db_write()` with callbacks for common service work. The lower-level transaction and row APIs cover parameterized joins and batched writes.

```sh
./build/app migrate status
./build/app migrate plan
./build/app migrate apply
./build/app backup before.db
./build/app checkpoint
```

Migrations run in order with checksummed ledger entries. Normal migrations and their ledger entries commit together. Back up into a new file, verify it with `migrate status`, and use the matching application version when restoring a pre-migration snapshot.

Call `bare_job_enqueue()` with the business transaction to commit the record and job together. The separate `app worker` process claims jobs with leases and retries failed work. Delivery is at least once. Design handlers for duplicate execution and keep external I/O outside write transactions. Jobs persist their rendering locale. Local blobs, replaceable clocks and fake mail/network fixtures use explicit dependencies.

The team starter ships editable English and German mail templates in `mail_templates/`. Both capture and SMTP invitations include a plain-text and an HTML body. Preview a sample message offline with `./build/app mail preview invitation de html > build/invitation-de.html`. Use `text` for the plain body or `eml` for the full message. Open private worker captures with a mail client to see the actual rendered invitation. [Email templates and previews](docs/email.md)

The team starter ships workspace-scoped full-text issue search, storage and issue quotas, stable percentage rollouts, and private exports. Use `app quotas` and `app flags` to configure the controls, then `app export request WORKSPACE OWNER_ID` and `app worker` to produce an NDJSON snapshot. Set `BARE_SCHEDULE_RETENTION=1` on the worker to expire old archives and credentials each night, or run `app retention enqueue` for an immediate pass. The network profile can also send signed webhooks from the durable SQLite outbox after the business commit.

[SQLite, migrations and backups](docs/storage.md) · [Jobs and scheduling](docs/jobs.md) · [Rollouts and expiring overrides](docs/rollouts.md) · [Invitation signing-key rotation](docs/secret-rotation.md) · [Webhook API](include/bare_webhook.h) · [Restore procedure](docs/deployment.md#restore-a-pre-migration-snapshot) · [Database API](include/bare_db.h)

## Cache an expensive read

Open a cache once in app state. Call `bare_cache_remember()` with a key, a TTL, a loader and a result buffer. A hit copies the cached bytes. A miss runs your loader and saves its result for later requests. Call `bare_cache_forget()` after a committed change. The in-process cache has a default ceiling of 64 entries and 64 KiB of values. For data that varies by workspace or reader, use trusted scope in the key and check current access before the lookup. Run `make cache-example` to see a route cache a public catalog and reload it after an edit. [Caching guide](docs/caching.md) · [Public API](include/bare_cache.h)

## Embed bare in a native host

The standalone app and embedders use the same library. The host chooses when to call `bare_server_start()`, can listen at `127.0.0.1:0` for an ephemeral port, and can send tasks back to its UI thread through a host dispatcher. Multiple servers can run in one process. Keep routes, callback context and other app state alive until stop completes. If stop returns a deadline result, continue draining accepted host callbacks and retry stop before destroying the instance.

```sh
make -j4
BARE_EMBED_TOKEN="$(openssl rand -hex 32)" ./build/embedded
```

The example prints its loopback listener. Export a token separately if you want to send requests from another terminal. It serves the authenticated native status route and a WebSocket echo for the `echo.v1` subprotocol. [Runnable example](examples/embedded/main.c) · [Embedding and CUI integration](docs/embedding.md)

## Deploy and operate

For a public service, run `app` as a separate least-privilege process and terminate HTTPS at Caddy. Caddy can serve HTTP/2 and HTTP/3 while the bare listener uses HTTP/1.1. Set the exact trusted `BARE_HOST` and external `BARE_ORIGIN`, and keep the backend on a private interface or network. A native host and its embedded web server share an address space. Use an authenticated local IPC boundary when a public web process needs desktop operations.

For a Linux single-executable release, use `bare build --profile static` with Docker. It writes `build/static/app`. Add `--network` for SMTP, S3 and OTLP over HTTP. Add `--images` for PNG and JPEG processing. The release bundles include a `scratch` Dockerfile that runs as UID/GID 65532. Provide a writable data volume, runtime configuration and secrets. Supply a CA bundle where the outbound TLS profile needs it. The optional TLS build also accepts a provisioned PEM certificate and key for direct HTTPS.

Run `bare doctor` or `./app doctor` before starting a deployment to check configuration, writable volumes and pending migrations. Add `--probe` for the configured SMTP relay and S3 bucket. Use `/health/live` for liveness, `/health/ready` for database readiness and `/metrics` with a separate `BARE_METRICS_KEY` bearer credential. Prometheus can scrape request timing histograms, connection and queue pressure, throttling, SQLite contention and durable job counters. The starter emits JSON HTTP and job logs with trace and span IDs when sampled. The included Collector configuration handles all three signals. Inspect your build with `./app version --json`, and keep database and file backups on a tested restore path. [Metrics and structured logs](docs/observability.md) · [Trace export](docs/trace-export.md)

[Deployment guide](docs/deployment.md) · [Operator tools](docs/operations.md) · [Dependency versions and security updates](third_party/NOTICE.md)

## Test, build and release

| Command | Run it from | Result |
| --- | --- | --- |
| `make -j4 test` | Framework | C runtime, embedding, socket and driver suites |
| `bare demo` | Generated app | Seed `build/demo.db` with two workspaces and scoped example issues |
| `bare doctor [--probe]` | Generated app or deployment | Readiness and optional credentialed driver checks |
| `bare test` | Generated app | Application, identity, authorization, SQLite upgrade and job fixtures |
| `bare test --profile api` | Generated app | App tests without the renderer and browser assets |
| `bare test --images` | Generated app | App tests with the optional PNG and JPEG library support |
| `bare check` | Generated app | Route contracts, generated output and OpenAPI |
| `node tools/browser/team.mjs` | Framework | Chromium navigation, sign-in fixture, htmx and admin flows |
| `node tools/browser/dev.mjs` | Framework | Template, CSS and C reload, including build failure and recovery |
| `python3 tools/data_smoke.py PATH/TO/app` | Framework | Export ownership, worker recovery and retention |
| `python3 tools/attachment_smoke.py PATH/TO/app` | Framework | Review, tenant isolation and image previews on an image-enabled build |
| `python3 tools/trace_smoke.py PATH/TO/app` | Framework | OTLP export, redaction and linked worker spans on a network-enabled build |
| `python3 tools/observability_smoke.py PATH/TO/app` | Framework | Prometheus p95 queries and correlated logs and traces through a real OpenTelemetry Collector |
| `python3 tools/services_smoke.py APP PROBE OAUTH2_PROXY CADDY` | Framework | Real Dex sign-in and linking, Mailpit inbox delivery and private RustFS round trip |
| `tools/static.sh starters/team` | Framework | Native musl binary |
| `tools/scratch-smoke.sh` | Framework | Non-root scratch image with an authenticated SQLite write |
| `python3 tools/benchmark.py starters/team/build/static/app` | Framework | Authenticated SQLite and mixed HTML/JSON benchmark |
| `build/docs-env/bin/python -m mkdocs build --strict` | Framework | Searchable documentation and checked links |

For browser tests, install the pinned Playwright package with `npm --prefix tools/browser ci`, run `tools/browser/node_modules/.bin/playwright install chromium`, then build the test-only app with `make -C starters/team BUILD="$PWD/build/browser" BARE_LIB_DIR="$PWD/build" TESTING=1`. Fixture identity and asset reload are absent from static release builds.

GitHub Actions runs compiler, sanitizer, browser, live staging services and static Linux lanes. The release page contains platform archives and checksums. Production Google, SMTP relay and S3 verification use the operator's deployment credentials. [Verification workflow](.github/workflows/verify.yml) · [Deployment verification](docs/deployment.md#verify-live-integrations) · [Release notes](docs/release.md) · [Publish the documentation](docs/publishing.md)

## Repository map

| Path | Contents |
| --- | --- |
| [include](include) | Public C APIs, ownership and threading contracts |
| [src/http](src/http) | Routing, middleware, lifecycle, diagnostics, files and WebSockets |
| [src/codec](src/codec) | Validation, typed binding, JSON and OpenAPI |
| [src/html](src/html) | Templates and htmx helpers |
| [src/auth](src/auth) | Broker identity adapter and reusable sessions |
| [src/db](src/db) | SQLite, migrations, backup and durable jobs |
| [src/io](src/io) | Cache, upload spool, storage, mail and selectable network drivers |
| [src/telemetry](src/telemetry) | Prometheus exposition, bounded logging, W3C trace context and optional OTLP trace export |
| [starters/team](starters/team) | Editable team app, settings, admin, migrations and app tests |
| [examples/embedded](examples/embedded) | Native host and UI-thread dispatch example |
| [tests](tests) | Runtime, driver and fuzz fixtures |
| [tools](tools), [config](config) | Project CLI, generators, asset pipeline, test scripts and proxy config |
| [skills/bare](skills/bare), [docs](docs) | Versioned agent recipes and searchable guides |
| [third_party](third_party/NOTICE.md) | Dependency pins, notices and update procedure |

Make compiles each C translation unit separately and tracks included headers. Use separate `BUILD` directories for each compiler or profile. bare is available under the [MIT license](LICENSE). Third-party components carry their own [notices](third_party/NOTICE.md).
