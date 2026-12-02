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

The browser attaches its session cookie automatically. Require a valid CSRF token as well before allowing a browser write. Render the current session's token in a hidden field and declare `csrf` in the form input contract. The starter uses this field in the issue editor.

```html
<input type="hidden" name="csrf" value="{{csrf}}">
```

Bind the form and compare the submitted value with the current session's token before calling the write service. In the starter this is `app_csrf(identity, input.csrf)`, which calls `bare_session_csrf()`. The server checks the origin on cookie-authenticated form writes, and the app handler owns the token check. Keep the workspace and resource authorization checks in the service, where browser and API requests can share them. [Issue form](../starters/team/templates/edit_fields.html) · [Form handler](../starters/team/web.c)

## Use sessions in a different app

Add `BARE_SESSION_SCHEMA` to a migration and implement your app's authorization callback. It can read the cookie, digest the token with `bare_secret_digest()` and load the record with `bare_session_read()`. Prepare a new session with `bare_session_prepare()`, store it with `bare_session_create()` in your transaction, and send the raw token only after the commit. Use `bare_session_revoke()` for logout or rotation. The schema requires a user ID and works without workspace tables. Store application state such as user preferences in app-owned records. [Session API](../include/bare_session.h) · [Starter authorization](../starters/team/identity.c)

Use `bare test` in a generated app for the session and policy checks. For real form submission, history navigation and expired-session behavior, run the [browser fixture](issue-editor.md#follow-the-edit-in-a-browser).
