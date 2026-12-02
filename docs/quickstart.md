---
description: Build the team starter, initialize a local SQLite database, and create your first issue from curl.
---

# Build and run an application

You will launch an issue tracker, create a workspace, issue a local API credential, and make an authenticated write to SQLite. The walkthrough uses a newly generated project and an empty database.

## Scaffold from a checkout

Install a C17 compiler, GNU Make 4.3 or newer, CMake, Python 3.12 or newer, patch, binutils, pkg-config and OpenSSL 3 headers. The browser starter also needs Node.js and npm. The first build fetches pinned dependencies. To try the app without the compilers, use the [prebuilt Linux walkthrough](https://github.com/mattmezza/bare#try-the-prebuilt-app) in the README.

```sh
make -j4 test
export PATH="$PWD/build:$PATH"
bare new issues --starter team
cd issues
bare test
./build/app migrate plan
./build/app migrate apply
./build/app bootstrap demo Demo https://example.test operator operator@example.test
BARE_INSECURE_LOOPBACK=1 bare dev
```

Open `http://127.0.0.1:8080/health/ready` and check for `{"status":"ready"}`. The app prints its address when it starts. Run later commands from the same directory so they use the same local `bare.db`.

## Create and read an issue

In a second terminal, move to the generated `issues` directory. Issue a scoped token for the first user in this fresh database and make your first request.

```sh
url=http://127.0.0.1:8080
token=$(./build/app token demo 1)

curl -fsS "$url/api/workspaces/demo/issues" \
  -H "Authorization: Bearer $token" \
  -H "Origin: $url" \
  -H 'Content-Type: application/json' \
  --data '{"issue_id":"first","title":"My first issue"}'

curl -fsS "$url/api/workspaces/demo/issues/first" \
  -H "Authorization: Bearer $token"
```

The response contains the issue identifier `first`, workspace `demo` and title `My first issue`. Replace the title with spaces and use a new issue identifier to see a structured 422 error. Follow [the issue editor](issue-editor.md) to update the existing record and verify the same policy through HTML and JSON.

The bootstrap creates a local account binding. A human browser sign-in requires a configured identity broker, or the compiled browser test fixture. See [setting up sign-in](deployment.md#caddy-and-broker) and [the browser test](issue-editor.md#follow-the-edit-in-a-browser).

## Try a project with demo data

From a generated app, run `bare demo` to build the fixture runner and create `build/demo.db`. The command refuses to overwrite an existing file. Pass `--output` with a new filename to make another copy. This creates Acme and Other, a same-workspace member, and public, private and cross-workspace issues.

```sh
bare demo
export BARE_DB="$PWD/build/demo.db"
bare doctor
owner=$(./build/app token acme 1)
member=$(./build/app token acme 3)
./build/app serve
```

In another shell, issue the same tokens against that database or export the ones you created. A GET to `/api/workspaces/acme/issues/private-draft` succeeds with the owner token and returns 404 with the member token. The production executable still expects a real broker for browser sign-in.

[Write a feature test](development.md#write-a-feature-test)

## Commands you will use next

| Command | Use it to |
| --- | --- |
| `bare doctor` | Check an existing build and its deployment settings |
| `bare demo` | Seed an isolated database for hands-on testing |
| `bare check` | Validate routes, typed contracts and generated OpenAPI |
| `bare dev` | Rebuild and refresh a local browser after editing |
| `bare test --profile api` | Test with the renderer and assets omitted |
| `bare build --profile static` | Build the Linux musl app using Docker |
| `./build/app migrate apply` | Apply ordered migrations |
| `./build/app version --json` | Inspect compiled application features |

Edit routes, services, contracts, templates and fixture tests in the starter. The build writes generated C to `build/`. The CLI installs the bundled skill at `.agents/skills/bare`.
