# bare

bare is a Linux-first C17 framework for SQLite applications, HTTP APIs, and native hosts. The project command is `bare`. Applications and embedders use `libbare`. Start with the [documentation](docs/index.md) or see the [release gates and measurements](docs/release.md).

## Build and boot the team starter

Install a C compiler, GNU Make 4.3+, CMake, Python 3.12+, `patch`, binutils, `pkg-config`, and OpenSSL 3 development files. Team HTML builds also use Node.js and npm. Make downloads and verifies the pinned C and browser dependencies.

```sh
make -j4
export PATH="$PWD/build:$PATH"
bare new issues --starter team
cd issues
bare test
./build/app migrate plan
./build/app migrate apply
./build/app serve
```

Open `http://127.0.0.1:8080/sign-in` or check readiness with `curl http://127.0.0.1:8080/health/ready`. For browser sign-in and invitation provisioning, configure the broker and operator commands in the [deployment guide](docs/deployment.md). Browser fixture tests use their own executable.

For a persistent project CLI installation, symlink `tools/bare.py` from the installed framework directory into a directory on `PATH`. Keep the source tree alongside the tool. The CLI records the framework path in generated projects, and `BARE_HOME` can override it after relocation.

## Workflows

| Command | Result |
| --- | --- |
| `make test` | Runtime socket, embedding and driver tests |
| `bare check` | Generated-contract, route and OpenAPI checks |
| `bare test` | Native application fixtures and upgrade tests |
| `bare test --profile api` | API-only fixtures with a binary in `build/api/app` |
| `bare explain route GET '/workspaces/{workspace_id}/issues/{issue_id}' --json` | Route, security mode, source and contract metadata |
| `bare generate crud issue_label --field label:text:80` | Typed declarations and an editable model and migration draft |
| `bare schema diff old-model.json features/issue_label/model.json` | Additive SQL draft |
| `bare dev` | Loopback supervisor with authenticated SSE reload |
| `bare build --profile static` | Native musl executable in the project's `build/static/app`, using Docker |
| `./build/app version --json` | Linked dependencies and enabled features |
| `./build/app migrate status\|plan\|apply` | Applied history, pending plan or migration run |
| `./build/app backup before.db` | A consistent SQLite snapshot to a new file |
| `./build/app checkpoint` | Passive WAL checkpoint statistics |
| `./build/app worker` | Poll and process durable jobs. Set `BARE_MAIL_DIR` to an existing private directory. |
| `./build/app admin grant USER_ID` | Grant access to the operator console when served with `BARE_ADMIN=1` |
| `python -m mkdocs build --strict` | Build and validate the [GitHub Pages documentation](docs/publishing.md) |

The generated starter includes the [bundled skill](skills/bare/SKILL.md) at `.agents/skills/bare/`. In an existing bare application, run `bare skill install` from its root.

## Reference applications

- **Team and API.** Use the scaffold above. For a credential-free browser test, run `npm --prefix tools/browser ci`, `tools/browser/node_modules/.bin/playwright install chromium`, then `make -C starters/team BUILD="$PWD/build/browser" BARE_LIB_DIR="$PWD/build" TESTING=1` and `node tools/browser/team.mjs` from the framework checkout.
- **Embedded host.** Run `make`, then `BARE_EMBED_TOKEN="$(openssl rand -hex 32)" ./build/embedded`. It prints a loopback address. See the [embedding and CUI recipe](skills/bare/references/embedding.md) for requests and shutdown.
- **Development loop.** With the generated app's migrations applied, run `bare dev`. Compiled changes restart the child after a successful build. Templates and CSS reload from published snapshots.
- **Files and WebSockets.** Enable the starter's file REST endpoints with `BARE_FILE_DIR` or connect to the embedded echo route. [Connection examples](docs/connections.md)
- **Operator console.** Set `BARE_ADMIN=1`, grant an existing local user, and visit `/admin`. [Console setup](docs/operations.md)
- **Headless static and scratch.** Build with `bare build --profile static`. From the framework checkout run `tools/static.sh starters/team` and `tools/scratch-smoke.sh` to exercise the reference binary and image. The [deployment guide](docs/deployment.md) covers the bare host, reverse proxy and restore procedures.

## Repository map

| Path | Contents |
| --- | --- |
| [include](include) | Public C interfaces and ownership rules |
| [src/http](src/http) | Routing, request and socket lifecycle, middleware, downloads and WebSockets |
| [src/auth](src/auth) | Verified identity adapter and reusable session store |
| [src/db](src/db) | SQLite, migrations, backups and durable jobs |
| [src/codec](src/codec), [src/html](src/html) | Typed binding, JSON, OpenAPI and server rendering |
| [src/io](src/io) | Blocking upload spool, cache, storage, mail and optional network drivers |
| [starters/team](starters/team) | Editable issue services, policies, templates, migrations and app tests |
| [examples/embedded](examples/embedded) | Runnable host-thread dispatch example |
| [tests](tests) | Socket, driver and fuzz fixtures |
| [tools](tools) | CLI, reproducible dependency build, code generation and diagnostics |
| [config](config) | Reverse-proxy configuration |
| [skills/bare](skills/bare) | Versioned skill with verified recipes |
| [third_party](third_party/NOTICE.md) | Dependency pins, notices and upgrade path |
| [docs](docs) | Searchable guides and GitHub Pages source |

Make builds one object per C translation unit and tracks included headers. Use separate `BUILD` directories when changing compiler or profile. The API profile omits the renderer, its templates and compiled browser assets.
