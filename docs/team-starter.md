---
description: Explore an example issue tracker with workspaces, a typed JSON API, htmx forms and a SQLite worker.
---

# Explore the team starter

The team starter is a complete example issue tracker. Use it to see how browser sign-in, workspace policies, JSON routes and jobs fit together.

## Set up the sample workspace

Set up the [CLI and browser build tools](quickstart.md#what-you-need-to-build). Select the team starter explicitly, then create a local workspace and its first owner.

```sh
bare new helpdesk --starter team
cd helpdesk
bare test
./build/app migrate apply
./build/app bootstrap demo Demo https://example.test operator operator@example.test
bare dev
```

This account is enough to try the API from curl. For browser sign-in follow the [identity broker setup](deployment.md#caddy-and-broker) or run the [credential-free browser fixture](issue-editor.md#follow-the-edit-in-a-browser).

## Create and read an issue

In a second terminal, open the app directory. Issue a bearer token for the first user in the fresh database. The token grants access to the `demo` workspace.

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

To explore a database with private and public issues in two workspaces, stop `bare dev` and run the demo from the generated app. `bare demo` creates `build/demo.db` and refuses to overwrite it. Use `--output` with a fresh filename for another copy.

```sh
bare demo
export BARE_DB="$PWD/build/demo.db"
bare doctor
./build/app serve
```

In another shell, set the same `BARE_DB` and issue a token with `./build/app token acme 1` for the owner or `./build/app token acme 3` for the member. A GET to `/api/workspaces/acme/issues/private-draft` succeeds with the owner token and returns 404 with the member token. The production executable expects a real broker for browser sign-in.

[Test workspace access](issue-editor.md#test-workspace-access)

## Explore the example

- [Edit an issue through JSON and HTML](issue-editor.md)
- [Generate a workspace resource](crud.md)
- [Upload, approve and download an attachment](team-files.md)
- [Try the starter's storage and job workflows](team-operations.md)
