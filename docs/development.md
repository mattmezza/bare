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
