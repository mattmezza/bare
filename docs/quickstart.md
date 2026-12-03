---
description: Start with a small C server or scaffold a REST API, browser app, or workspace application.
---

# Build and run an application

Start with a route you can read in one screen. The default scaffold gives you a plain C handler, a readiness endpoint, and a test.

## Scaffold from a checkout

From the bare checkout, put the CLI on your path. The CLI is a Python tool. This first command only creates a symlink to it.

```sh
make cli
export PATH="$PWD/build:$PATH"
bare new fieldnotes
cd fieldnotes
bare test
```

Pick any unused directory name. The first `bare test` builds the native dependencies, generates C from your contracts and runs your route test. See the [build tools](#what-you-need-to-build) below for the packages it uses.

## Start the app

```sh
bare dev
```

Open `http://127.0.0.1:8080/` or use the address printed by the server. The response is `Hello from bare`. Next, [add a route in C](http.md#add-a-route). Save `routes.c` and `bare dev` recompiles and restarts the server.

## Choose a starter

| Starter | What you get | Command |
| --- | --- | --- |
| **Minimal** | Plain C, a route and a request test | `bare new fieldnotes` |
| **REST API** | Bearer-protected JSON, input contracts, SQLite and OpenAPI | `bare new inventory --starter rest-api` |
| **Webmaster** | Server-rendered pages, htmx, SQLite, Tailwind and Alpine | `bare new studio --starter webmaster` |
| **Team** | A complete issue tracker with sign-in, workspaces, jobs and operator tools | `bare new helpdesk --starter team` |

Use `bare new --help` to see the available starters. Follow the [REST API example](starter-recipes.md#rest-api), [Webmaster example](starter-recipes.md#webmaster), or [team walkthrough](team-starter.md) to run each app.

## What you need to build

| Tool | What it does |
| --- | --- |
| GCC or Clang with C17 support, GNU Make 4.3+, and binutils | Compile C, run the project build, and assemble static archives with `ar`. |
| CMake and `patch` | Build the pinned libevent and wslay libraries and apply bare's adapter patches. Your app still uses Make. |
| Python 3.12+ | Run `bare`, verify dependency archives, generate contract binders, and embed templates or migrations. |
| `pkg-config` and OpenSSL 3 development files | Locate and link libcrypto. bare uses it for operations such as SHA-256 and authenticated integrations. |
| Node.js and npm | For **Webmaster** and **Team**, install the pinned Tailwind CLI and compile CSS. The optional browser test suite also uses Node to run Playwright. |

Minimal and REST API builds skip Node and npm. htmx and Alpine are pinned browser assets fetched and embedded at build time. The compiled server runs as a C executable. For a static build, the Docker builder provides the native toolchain and libraries. To try a compiled Linux app without building anything, get a [prebuilt download](https://github.com/mattmezza/bare/releases).

<div id="create-and-read-an-issue" aria-hidden="true"></div>
<div id="try-a-project-with-demo-data" aria-hidden="true"></div>

## Commands you will use next

| Command | Use it to |
| --- | --- |
| `bare check` | Validate routes, typed contracts and generated OpenAPI |
| `bare dev` | Recompile and restart after a C edit, with live refresh for browser starters |
| `bare test --profile api` | Test with the renderer and browser assets omitted |
| `bare build --profile static` | Build a Linux musl executable using Docker |
| `bare doctor` | Check an existing build and its deployment settings |
| `./build/app migrate apply` | Apply ordered migrations in a SQLite-backed project |
| `./build/app version --json` | Inspect compiled features and dependencies |

The build writes generated C to `build/`. The bundled agent skill is in `.agents/skills/bare`.
