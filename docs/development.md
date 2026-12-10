# Edit and test locally

Run `bare dev` in the generated app. Apply migrations first if the app has a database. It starts a loopback server and prints the listener address. Set `BARE_LISTEN=127.0.0.1:0` for an ephemeral port. Use the same database path when building, migrating and serving.

| Edit | What the supervisor does |
| --- | --- |
| A template under `templates/` or `features/*/` | Publishes a new view snapshot and refreshes full documents |
| A Tailwind input under `assets/` | Compiles CSS and publishes the new asset generation |
| App C source or a contract | Compiles and starts a candidate, then falls back to the last healthy build if readiness fails |
| A C edit with a compiler error | Prints the compiler diagnostic and continues serving the last healthy child |
| SQL under `migrations/` | Prints the commands for reviewing and applying the migration |

For sources built by your project's Makefile, add a quoted `--watch` glob for each set of files. These paths are relative to the project root. `**` matches nested directories.

```sh
bare dev --watch 'pwa/**/*.svelte' --watch 'pwa/**/*.js'
```

Declare those files as dependencies of your generated assets in Make so the rebuild includes the edits. When a matching file is created, changed or removed, the supervisor runs the same build and readiness check as for a C edit.

In Webmaster and Team, an open document subscribes to the local reload endpoint over authenticated SSE. When it reconnects after a restart, it compares the active generation and refreshes if needed. The reload route and script are compiled only for development. The application WebSocket API works independently. [WebSocket and file API guide](connections.md)

## Follow a feature from HTTP to SQLite

1. Find the route and access policy with `bare explain route METHOD PATTERN --json`.
2. Change accepted values in `contracts.json`. The generated binder copies and checks request data, and its named output spec describes the emitted JSON fields.
3. Put visibility and edits in the feature service. Use the service from both the HTML handler and JSON route. Bind workspace and resource IDs in SQL before applying pagination.
4. Render the form with escaped values. Put the fields and their validation message inside the same fragment element so htmx can swap it on success or a 422.
5. Add an ordered migration when data needs to be stored. Use `bare build` to compile it, then `./build/app migrate plan` to inspect it before applying. Restart the supervisor after changing the ledger.

See [routes](http.md), [input contracts](validation.md) and [HTML rendering](html.md) for the APIs involved. [Worked CRUD example](crud.md)

## Debug a running request or job

| Symptom | Where to start |
| --- | --- |
| Wrong handler, unexpected 403 or rejected input | Run `bare explain route METHOD PATTERN --json` to find the handler, guard and contracts. Run `bare check` after editing a route or contract. |
| HTML or JSON behavior differs by account | Reproduce with `bare test` and supply the credentials for the role or tenant you want to test. Use the browser network panel to inspect the request and its `X-Request-Id`. |
| Slow or failed response | Look up the request ID in structured stderr or the operator console. Check queue and handler timing. Match `trace_id` across web and worker logs when sampled. |
| Job or email failed | Run `./build/app jobs`, `./build/app worker --once`, or `./build/app mail preview invitation en html`. The console shows failed jobs, retry state and the audit trail. |
| App fails startup or integration calls | Run `bare doctor`, then `bare doctor --probe` for configured SMTP and S3. Inspect `./build/app version --json` for the build's enabled features. |
| Suspected crash or race in C | Attach GDB or LLDB to a native debug build. Run the sanitizer tests for memory errors and the separate ThreadSanitizer lane for races. |

Build with optimizations off to debug a handler. Here the breakpoint is the `hello` handler from the [HTTP guide](http.md#add-a-route). Use your normal local database and settings, then request `/hello` from another terminal.

```sh
CFLAGS='-O0 -g3' bare build
gdb -ex 'break hello' -ex run --args ./build/app serve
```

Use `bare dev` when you want the supervisor to restart the child after a C edit. Use the debugger command when you need breakpoints that stay with one process. [Operator console](operations.md) · [Prometheus and logs](observability.md) · [Framework sanitizer lanes](../.github/workflows/verify.yml)

## Choose the shortest verification path

Use `bare check` for route and contract checks and `bare test` for authorization, migrations and the shared request path. Add `--profile api` to check business rules in a binary without the HTML renderer. Use socket or browser tests when the behavior depends on a real connection, cookie handling or history restoration.

## Write a feature test

Call `bare_test_request()` with the application's route configuration and check the response. This dispatches through the same handlers and guards as a network request.

```c
bare_test_response reply;
assert(bare_test_request(&app, &(bare_test_input){
    .method = BARE_GET,
    .target = "/hello",
}, &reply) == BARE_OK);
assert(reply.code == 200);
bare_test_response_destroy(&reply);
```

For a protected route, supply ordinary credentials in `.headers` and point the app at a temporary database. Supply an explicit clock to test expiry without sleeping. Use `bare_test_header()` to inspect response headers before destroying the result.

[Dispatch API](../include/bare.h) · [Workspace denial test and browser fixture](issue-editor.md#test-workspace-access)
