---
description: Follow a team starter issue edit through a generated binder, workspace policy, SQLite transaction and htmx or JSON response.
---

# Build an issue editor

Edit the starter's first issue over JSON, then try the same operation in a browser. Both routes use the same issue service and current workspace policy. Use the app, record and API token from the [team starter tour](team-starter.md#create-and-read-an-issue).

## Send an edit

Create a record from the API example in the team starter tour. Then submit this request with the same bearer token.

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

Expect HTTP 200 and `"title":"Finish the issue editor"`. The binder gets `demo` and `first` from the URL and `title` and `private` from the JSON. `"private":false` asks to make the issue public. Omitting `private` keeps its current setting. Only the workspace owner may change that setting on an existing issue.

| Try | Expect |
| --- | --- |
| Use `"private":0` with a fresh idempotency key | 422 and a `type` field error |
| Change the workspace slug to one outside the token scope | 404 for a validly formed edit |
| Omit `If-Match` with a fresh idempotency key | 428, meaning the edit needs a revision |
| Use an old `If-Match` tag with a fresh idempotency key | 412, meaning the issue has changed |

Fetch the issue and reconcile your changes before retrying with a fresh tag. Read [safe edits and retries](write-correctness.md) for when to reuse the idempotency key.

## Follow the edit in a browser

Sign in with the broker set up in the [deployment guide](deployment.md#caddy-and-broker), then open the issue from its workspace. Change the title and submit. htmx swaps the updated editor into the page. Submit an invalid title to see inline feedback and a 422 response. The hidden revision detects conflicting edits and displays the current editor so you can review it. You can visit the same URL directly or restore it from browser history to load the full page. [Form protection](sessions.md#protect-a-browser-write)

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

The [jobs guide](jobs.md) covers retries and delivery.

## Test workspace access

The generated team app includes `testkit.h` and a private fixture runner used by `bare test`. Create a fixture with `app_test_open()`, select an owner, same-workspace member, outsider or anonymous actor with `app_test_as()`, and send a request through the registered application using `app_test_send()`. The fixture obtains ordinary session or API credentials and dispatches through the same routes, binders and policies as a running app. It uses a temporary SQLite database under `TMPDIR`.

```c
app_test test;
bare_test_response reply;
assert(app_test_open(&test, 100000) == BARE_OK);
assert(app_test_as(&test, TEST_MEMBER, TEST_API) == BARE_OK);
assert(app_test_send(&test, BARE_GET, "/api/workspaces/acme/issues/private-draft",
                     (bare_str){0}, &reply) == BARE_OK);
assert(reply.code == 404);
bare_test_response_destroy(&reply);
app_test_close(&test);
```

Use `app_test_advance()` for expiry and delayed jobs. Use `app_test_pending()`, `app_test_run_job()` and `app_test_mail()` to exercise effects after a permitted write. The shipped fixture tests check both a denied write that queues nothing and an allowed edit that renders localized capture mail. The HTML case submits an actual CSRF-protected invitation. A generated CRUD feature also includes its own editable loopback test that checks cross-workspace access and same-workspace unauthorized writes.

[Compiling fixture cases](../starters/team/tests.c) · [Test kit contract](../starters/team/testkit.h) · [Generated CRUD example](crud.md)

## Find the feature's pieces

| To change… | Open |
| --- | --- |
| Accepted input or JSON response fields | [contracts.json](../starters/team/contracts.json) |
| The method, URL or access mode | [routes.c](../starters/team/routes.c) |
| Binding or response formatting | [api.c](../starters/team/api.c) or [web.c](../starters/team/web.c) |
| Workspace and field permissions, the write or the job | [issues.c](../starters/team/issues.c) |
| The HTML form or htmx swap target | [edit_fields.html](../starters/team/templates/edit_fields.html) |
| Allowed and denied cases across two workspaces | [tests.c](../starters/team/tests.c) |

To extend the feature, start with [validation](validation.md) when adding a field or with the [CRUD generator](crud.md) for a new workspace resource.
