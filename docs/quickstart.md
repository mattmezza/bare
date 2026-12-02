---
description: Build the team starter, initialize a local SQLite database, and create your first issue from curl.
---

# Build and run an application

Run the team starter, then use `curl` to create an issue. You’ll set up one local workspace and make your first authenticated request without external credentials.

## Scaffold from a checkout

You’ll need GCC or Clang with C17 support, GNU Make 4.3+, CMake, Python 3.12+, patch, binutils, pkg-config, OpenSSL 3 headers, Node.js and npm. The first build downloads pinned dependencies. To skip the source build, follow the [prebuilt Linux walkthrough](https://github.com/mattmezza/bare#try-the-prebuilt-app).

```sh
make -j4
export PATH="$PWD/build:$PATH"
bare new issues --starter team
cd issues
bare test
```

`bare` is the project tool. `bare test` builds your generated app and runs its tests. Use the resulting `./build/app` binary for database and account commands.

## Start the app

Review the migrations, apply them to the local SQLite database, then create a workspace and its first owner.

```sh
./build/app migrate plan
./build/app migrate apply
./build/app bootstrap demo Demo https://example.test operator operator@example.test
bare dev
```

Open `http://127.0.0.1:8080/health/ready`. When it returns `{"status":"ready"}`, leave `bare dev` running. If you set a different listener, use the address printed by the app. Run the remaining commands from the same `issues` directory so they use the same local `bare.db`.

## Create and read an issue

In a second terminal, change into `issues`. Issue a bearer token for the first user in the fresh database. The token grants access to the `demo` workspace.

```sh
url=http://127.0.0.1:8080
token=$(./build/app token demo 1)
```

Send a JSON body to create the issue, then fetch it by ID.

```sh
curl -fsS "$url/api/workspaces/demo/issues" \
  -H "Authorization: Bearer $token" \
  -H "Origin: $url" \
  -H 'Content-Type: application/json' \
  --data '{"issue_id":"first","title":"My first issue"}'

curl -fsS "$url/api/workspaces/demo/issues/first" \
  -H "Authorization: Bearer $token"
```

The response includes `"issue_id":"first"`, `"workspace_id":"demo"` and `"title":"My first issue"`. To see field validation, repeat the create request with a new issue ID and a title made of spaces. Use `curl -i` in place of `curl -fsS` to see the 422 response and its body.

Next, [edit this issue](issue-editor.md#send-an-edit) or [add your own route](http.md#add-a-route). To sign in through the browser, configure an identity broker or run the credential-free browser fixture. [Sessions and CSRF](sessions.md) · [Browser fixture](issue-editor.md#follow-the-edit-in-a-browser)

## Try a project with demo data

To explore a database with private and public issues in two workspaces, stop the quick start's `bare dev` and run the demo from the generated app. `bare demo` creates `build/demo.db` and refuses to overwrite it. Use `--output` with a fresh filename for another copy.

```sh
bare demo
export BARE_DB="$PWD/build/demo.db"
bare doctor
./build/app serve
```

In another shell, set the same `BARE_DB` and issue a token with `./build/app token acme 1` for the owner or `./build/app token acme 3` for the member. A GET to `/api/workspaces/acme/issues/private-draft` succeeds with the owner token and returns 404 with the member token. The production executable expects a real broker for browser sign-in.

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

Edit routes, services, `contracts.json`, templates and fixture tests in the generated app. The build writes generated C to `build/`. Find the bundled agent skill at `.agents/skills/bare`.
