---
description: Scaffold a bare project, prepare SQLite and make your first request.
---

# Build and run an application

Scaffold a project, start an HTTP server and add a four-line C handler.

## Scaffold from a checkout

In the bare repository, run these commands. You’ll need GCC or Clang with C17 support, GNU Make 4.3+, CMake, Python 3.12+, patch, binutils, pkg-config, OpenSSL 3 headers, Node.js and npm. The first build downloads pinned dependencies. For a prebuilt app, see the [Linux downloads](https://github.com/mattmezza/bare/releases).

```sh
make -j4
export PATH="$PWD/build:$PATH"
bare new fieldnotes
cd fieldnotes
bare test
```

`fieldnotes` is your project directory. Pick any unused directory name. Use `bare` to build and test the project. The generated executable at `build/app` runs the server and database commands.

## Start the app

```sh
./build/app migrate plan
./build/app migrate apply
bare dev
```

Open `http://127.0.0.1:8080/health/ready`. It should return `{"status":"ready"}`. Leave `bare dev` running. If you change the listener, use the address it prints.

## Make your first request

Add a public `GET /hello` in `routes.c`. There are two pieces of C to paste, one handler and one route entry. `bare dev` recompiles the app when you save.

[Add the route](http.md#add-a-route)

<div id="create-and-read-an-issue" aria-hidden="true"></div>
<div id="try-a-project-with-demo-data" aria-hidden="true"></div>

## Where to go next

- [Validate input](validation.md) and [return JSON](http.md#inspect-a-json-endpoint).
- [Render a page or an htmx fragment](html.md).
- [Use SQLite](storage.md) or [enqueue a background job](jobs.md).
- [Explore the complete team starter](team-starter.md) when you want a worked application with sign-in and workspaces.

## Commands you will use next

| Command | Use it to |
| --- | --- |
| `bare check` | Validate routes, typed contracts and generated OpenAPI |
| `bare dev` | Rebuild and refresh a local browser after editing |
| `bare test --profile api` | Test with the renderer and assets omitted |
| `bare build --profile static` | Build the Linux musl app using Docker |
| `bare doctor` | Check an existing build and its deployment settings |
| `./build/app migrate apply` | Apply ordered migrations |
| `./build/app version --json` | Inspect compiled application features |

Edit routes, services, `contracts.json`, templates and tests in the generated app. The build writes generated C to `build/`. The bundled agent skill is in `.agents/skills/bare`.
