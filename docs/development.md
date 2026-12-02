# Edit and test locally

Run `bare dev` in the generated app after applying migrations. It starts a loopback server and prints the listener address. Set `BARE_LISTEN=127.0.0.1:0` for an ephemeral port. Use the same database path when building, migrating and serving.

| Edit | What the supervisor does |
| --- | --- |
| A template under `templates/` or `features/*/` | Publishes a new view snapshot and refreshes full documents |
| A Tailwind input under `assets/` | Compiles CSS and publishes the new asset generation |
| App C source or a contract | Compiles and starts a candidate, then falls back to the last healthy build if readiness fails |
| A C edit with a compiler error | Prints the compiler diagnostic and continues serving the last healthy child |
| SQL under `migrations/` | Prints the commands for reviewing and applying the migration |

An open document subscribes to the local reload endpoint over authenticated SSE. When it reconnects after a restart, it compares the active generation and refreshes if needed. The reload route and script are compiled only for development. The application WebSocket API works independently. [WebSocket and file API guide](connections.md)

## Follow a feature from HTTP to SQLite

1. Find the route and access policy with `bare explain route METHOD PATTERN --json`.
2. Change accepted values in `contracts.json`. The generated binder copies and checks request data, and its named output spec describes the emitted JSON fields.
3. Put visibility and edits in the feature service. Use the service from both the HTML handler and JSON route. Bind workspace and resource IDs in SQL before applying pagination.
4. Render the form with escaped values. Put the fields and their validation message inside the same fragment element so htmx can swap it on success or a 422.
5. Add an ordered migration when data needs to be stored. Use `bare build` to compile it, then `./build/app migrate plan` to inspect it before applying. Restart the supervisor after changing the ledger.

Use the [CRUD generator](crud.md) for a new workspace resource. The issue starter also has a complete example of a hand-written feature. [Route table](../starters/team/routes.c) · [Issue service](../starters/team/issues.c) · [Edit form](../starters/team/templates/edit_fields.html)

## Debug a running request or job

| Symptom | Where to start |
| --- | --- |
| Wrong handler, unexpected 403 or rejected input | Run `bare explain route METHOD PATTERN --json` to find the handler, guard and contracts. Run `bare check` after editing a route or contract. |
| HTML or JSON behavior differs by account | Use `bare demo` for a seeded local database, or reproduce with `bare test` and choose the owner, member or outsider fixture. Use the browser network panel to inspect the request and its `X-Request-Id`. |
| Slow or failed response | Look up the request ID in structured stderr or the operator console. Check queue and handler timing. Match `trace_id` across web and worker logs when sampled. |
| Job or email failed | Run `./build/app jobs`, `./build/app worker --once`, or `./build/app mail preview invitation en html`. The console shows failed jobs, retry state and the audit trail. |
| App fails startup or integration calls | Run `bare doctor`, then `bare doctor --probe` for configured SMTP and S3. Inspect `./build/app version --json` for the build's enabled features. |
| Suspected crash or race in C | Attach GDB or LLDB to a native debug build. Run the sanitizer tests for memory errors and the separate ThreadSanitizer lane for races. |

To stop before the issue service updates SQLite, build the app with optimizations off and start it under your debugger. Use the same database and environment you would use for a normal local `serve` run, then send the edit from a browser or another terminal.

```sh
CFLAGS='-O0 -g3' bare build
gdb -ex 'break issues_update' -ex run --args ./build/app serve
```

Use `bare dev` when you want the supervisor to restart the child after a C edit. Use the debugger command when you need breakpoints that stay with one process. [Operator console](operations.md) · [Prometheus and logs](observability.md) · [Framework sanitizer lanes](../.github/workflows/verify.yml)

## Choose the shortest verification path

Use `bare check` for route and contract checks and `bare test` for authorization, migrations and the shared request path. Add `--profile api` to check the same business rules in a binary without the HTML renderer. The generated team starter includes these tests. A real socket, browser history or a development restart needs the corresponding integration test from the framework checkout.

```sh
make -j4 test
make -C starters/team BUILD="$PWD/build/browser" BARE_LIB_DIR="$PWD/build" TESTING=1
npm --prefix tools/browser ci
tools/browser/node_modules/.bin/playwright install chromium
node tools/browser/team.mjs
node tools/browser/dev.mjs
```

The browser login fixture is available only in an explicitly compiled loopback test binary. The smoke test exercises the same SQLite session and workspace authorization as the deployed app. For a real provider, use the [broker configuration](deployment.md#caddy-and-broker).

## Write a feature test

The generated team app includes `testkit.h` and a private fixture runner used by `bare test`. Create a fixture with `app_test_open()`, select an owner, same-workspace member, outsider or anonymous actor with `app_test_as()`, and send a request through the registered application using `app_test_send()`. The fixture obtains ordinary session or API credentials and dispatches through the same routes, binders and policies as a running app. It uses a temporary SQLite database under `TMPDIR`.

```c
app_test test;
bare_test_response reply;
assert(app_test_open(&test, 100000) == BARE_OK);
assert(app_test_as(&test, TEST_MEMBER, TEST_API) == BARE_OK);
assert(app_test_send(&test, BARE_GET, "/api/workspaces/acme/issues/private-draft",
                     (bare_str){0}, &reply) == BARE_OK);
assert(reply.code == 404);
bare_test_response_destroy(&reply);
app_test_close(&test);
```

Use `app_test_advance()` for expiry and delayed jobs. Use `app_test_pending()`, `app_test_run_job()` and `app_test_mail()` to exercise effects after a permitted write. The shipped fixture tests check both a denied write that queues nothing and an allowed edit that renders localized capture mail. The HTML case submits an actual CSRF-protected invitation. A generated CRUD feature also includes its own editable loopback test that checks cross-workspace access and same-workspace unauthorized writes.

[Compiling fixture cases](../starters/team/tests.c) · [Test kit contract](../starters/team/testkit.h) · [Generated CRUD example](crud.md)
