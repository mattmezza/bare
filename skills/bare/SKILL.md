---
name: bare
description: Build and maintain bare C applications using the bare CLI, typed contracts, SQLite migrations, htmx templates, workspace policies, durable jobs, and native embedding.
---

# bare

Framework version `0.8.1`.

```sh
bare new fieldnotes
cd fieldnotes
bare test
bare dev
```

The default scaffold is minimal. Use `--starter rest-api` for SQLite and JSON, `--starter webmaster` for htmx and Alpine, or `--starter team` for workspaces. In a database-backed app, run `./build/app migrate apply` before `bare dev`.

Run `bare check` for route and generated-contract checks. Use `bare explain route METHOD PATTERN --json` to locate a route and its input. Pass the declared pattern with braces. The executable is `build/app`. Run `bare doctor` to check deployment settings and `bare demo` to seed a private local fixture in a team app.

Start with the closest recipe. The feature recipes use the team starter as a worked application.

- [Routes, JSON, htmx forms, write correctness and rollout controls](references/feature.md)
- [Call an HTTPS provider with a replaceable client](references/http-client.md)
- [Schema, request transactions, backfills, rollback and backups](references/schema.md)
- [Cache an expensive read](references/caching.md)
- [Broker login, per-actor limits and workspace denial tests](references/identity.md)
- [Durable jobs, email previews and invitation key rotation](references/jobs.md)
- [Attachments, WebSockets, metrics, logs and traces](references/connections.md)
- [Embedding in a native or CUI host](references/embedding.md)
- [Static build and deployment](references/deploy.md)

Edit source contracts and templates. Generated C lives in `build/`. Branch on status at the call site and keep application authorization inside the service used by every transport.

For a slow or unexpected request, start with the route inspector and the `X-Request-Id` response header. Look up the ID in JSON stderr or the operator console. Use `bare test` to reproduce access and validation with local fixtures.
