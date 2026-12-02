---
description: Choose session or API token access and protect cookie-authenticated forms with CSRF tokens.
---

# Sessions and CSRF

The team starter uses a session for someone signed in through a browser. Use a workspace bearer token for an API client. Pick the matching access mode when you declare a route.

| Caller | Route access | Credential |
| --- | --- | --- |
| Signed-in browser | `BARE_SESSION` | `bare_session` cookie |
| Signed-in browser on a workspace route | `BARE_WORKSPACE_MEMBER` | `bare_session` cookie and current membership |
| Script or service | `BARE_API_TOKEN` | `Authorization: Bearer …` |

The local session starts after a verified identity is matched to a local account or an invitation is accepted. For provider setup and an invite-only sign-in, follow the [Caddy and broker guide](deployment.md#caddy-and-broker). To make a token-authenticated request, follow the [quick start](quickstart.md#create-and-read-an-issue).

## How a session works

After sign-in, the starter gives the browser an opaque random token and stores its digest, local user ID, expiry and CSRF secret in SQLite. Each protected request looks up the digest and checks expiry. The starter expires sessions after eight hours. Logout revokes the session and expires the cookie. Linking a new identity rotates the session. The next authorization check sees a revoked session, while a request already authorized can finish.

`bare_response_cookie()` sets a host-only cookie with `Path=/`, `HttpOnly` and `SameSite=Lax`. Set its `secure` argument to true on HTTPS. Use `bare_request_cookie()` to read it. [Session and cookie declarations](../include/bare_session.h) · [Request and response API](../include/bare.h)

## Protect a browser write

The browser attaches the session cookie automatically. The team starter also requires proof that the write came from a page that knew the session's CSRF token. Put `{{{csrf_field}}}` inside an HTML or htmx form.

```html
<form method="post">
  {{{csrf_field}}}
  <label>Title <input name="title" value="{{title}}" required></label>
  <button type="submit">Save</button>
</form>
```

The HTML renderer inserts a hidden input named `csrf`. On POST, PUT, PATCH or DELETE, bare checks it against the verified session before the route layers and handler run. A missing or incorrect token returns 403. The server also checks the origin of cookie-authenticated writes. Form contracts can declare just the fields the service needs, such as `title`. Keep resource authorization in the shared service. [Issue form](../starters/team/templates/edit_fields.html) · [Form handler](../starters/team/web.c)

URL-encoded and multipart forms can submit the hidden input. For JSON or raw uploads from a session-authenticated page, send `X-CSRF-Token` using the verified token from `bare_request_csrf()`. If the header is present, bare verifies that value. Bearer-token routes, public routes and safe methods use their normal access rules. [Multipart and raw upload guide](connections.md)

### Enable the check in your own app

Set `.protect_session_writes = true` on `bare_app`. In your authorization callback, call the following after successfully loading the session, then propagate the returned status.

```c
bare_status status = bare_request_set_csrf(request,
    (bare_str){session.csrf, BARE_SECRET_LENGTH});
```

This is already enabled in the team starter. If you're upgrading an existing app with manual checks, wire the guard and switch templates first. Then remove the redundant token checks and `csrf` fields from form contracts. Keep the provider's own sign-in correlation and login controls on public sign-in routes. [Starter guard](../starters/team/identity.c) · [Session API](../include/bare_session.h)

## Use sessions in a different app

Add `BARE_SESSION_SCHEMA` to a migration and implement your app's authorization callback. It can read the cookie, digest the token with `bare_secret_digest()` and load the record with `bare_session_read()`. Prepare a new session with `bare_session_prepare()`, store it with `bare_session_create()` in your transaction, and send the raw token only after the commit. Use `bare_session_revoke()` for logout or rotation. The schema requires a user ID and works without workspace tables. Store application state such as user preferences in app-owned records. [Session API](../include/bare_session.h) · [Starter authorization](../starters/team/identity.c)

Use `bare test` in a generated app for the session and policy checks. For real form submission, history navigation and expired-session behavior, run the [browser fixture](issue-editor.md#follow-the-edit-in-a-browser).
