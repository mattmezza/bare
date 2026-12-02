---
description: Follow a team starter issue edit through a generated binder, workspace policy, SQLite transaction and htmx or JSON response.
---

# Build an issue editor

This guide follows the issue editor in the team starter. The same service handles edits from a browser form, an API client, or a trusted native caller. Start with a generated `issues` app from the [quick start](quickstart.md).

## Find the feature's pieces

| File | Role in an edit |
| --- | --- |
| [contracts.json](../starters/team/contracts.json) | Declare accepted path and body fields for form and API clients |
| [routes.c](../starters/team/routes.c) | Connect the method, URL, access mode, contract and handler |
| [api.c](../starters/team/api.c) and [web.c](../starters/team/web.c) | Bind the request and format the response for that client |
| [issues.c](../starters/team/issues.c) | Re-check workspace membership, enforce row and field rules, update SQLite and queue the event |
| [issue editor](../starters/team/templates/edit_fields.html) | Render a form with CSRF and replace the editor on an htmx response |
| [tests.c](../starters/team/tests.c) | Exercise actual handlers with two workspaces and allowed and denied edits |

## Send an edit

Create a record from the API example in the quick start. Then submit this request with the same bearer token.

```sh
url=http://127.0.0.1:8080
issue="$url/api/workspaces/demo/issues/first"
etag=$(curl -fsS -D - -o /dev/null -H "Authorization: Bearer $token" "$issue" |
  tr -d '\r' | sed -n 's/^[Ee][Tt][Aa][Gg]: //p')
curl -i -X PATCH "$issue" \
  -H "If-Match: $etag" \
  -H 'Idempotency-Key: first-issue-edit-1' \
  -H "Authorization: Bearer $token" \
  -H "Origin: $url" \
  -H 'Content-Type: application/json' \
  --data '{"title":"Finish the issue editor","private":false}'
```

The route binds `demo` and `first` from the URL, and binds `title` and `private` from the JSON body. Supplying `private: false` asks the service to make that issue public. Omitting `private` keeps its current setting. Only the workspace owner may change that setting on an existing issue. Try the same request with `"private":0` to see a field-level 422, or replace the workspace slug with one outside the token scope to see a 404 for a validly formed edit.

An edit or delete requires a current strong tag. A missing tag returns 428 and a stale tag returns 412. Fetch the issue and reconcile your changes before retrying with a fresh tag. The [write correctness guide](write-correctness.md) explains durable retries.

## Follow the edit in a browser

Sign in with the broker set up in the [deployment guide](deployment.md#caddy-and-broker), then open the issue from its workspace. The form submits to its HTML route. That handler checks the CSRF token before calling the issue service. On success it renders the updated editor. The hidden revision detects conflicting edits and fetches the current editor for review. An invalid title causes HTTP 422 and renders the same editor with inline feedback. The full URL also loads as a page after a direct navigation or history restoration.

For a reproducible browser session without external credentials, run the Chromium fixture from the bare checkout.

```sh
npm --prefix tools/browser ci
tools/browser/node_modules/.bin/playwright install chromium
make -C starters/team BUILD="$PWD/build/browser" BARE_LIB_DIR="$PWD/build" TESTING=1
node tools/browser/team.mjs build/browser/app
```

The fixture signs in as an invitee, edits an issue, tests validation, navigates history and verifies that cross-workspace content stays hidden. Fixture identities are compiled into this test build. [Chromium fixture](../tools/browser/team.mjs) · [Test and edit loop](development.md)

## Check the edit and job together

The write transaction checks permission using current membership and issue data. It updates the row and enqueues its notification in the same commit. A failed operation rolls back both writes. A worker can render the notification using the locale captured with the job.

```sh
./build/app jobs
install -d -m 700 mail
BARE_MAIL_DIR="$PWD/mail" ./build/app worker --once
bare test
bare test --profile api
```

The [SQLite and jobs guide](storage.md) covers retries and delivery. The [validation guide](validation.md) explains how to add a field to a contract.
