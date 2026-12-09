---
description: Choose session or API token access and protect cookie-authenticated forms with CSRF tokens.
---

# Sessions and CSRF

Use a session for a signed-in browser and a bearer credential for an API client. Declare the access mode on the route. Your authorization callback decides how a verified credential maps to a local account or workspace.

| Caller | Route access | Credential |
| --- | --- | --- |
| Signed-in browser | `BARE_SESSION` | Session cookie |
| Signed-in browser on a workspace route | `BARE_WORKSPACE_MEMBER` | Session cookie and current membership |
| Any browser, signed in or not | `BARE_OPTIONAL_SESSION` | Session cookie when present |
| Script or service | `BARE_API_TOKEN` | `Authorization: Bearer …` |

Start a local session after matching a verified identity to an authorized local account. For provider setup, see [Caddy and the identity broker](deployment.md#caddy-and-broker).

## Serve signed-in and signed-out visitors

A home page often shows a sign-in prompt to a visitor and the dashboard to a member. Declare it with `BARE_OPTIONAL_SESSION` instead of calling your guard from a public handler.

```c
static bare_response *home(bare_request *request)
{
    const app_actor *actor = bare_request_actor(request);
    return actor ? render_dashboard(request, actor) : bare_redirect(request, "/sign-in");
}
```

bare calls the app's `authorize` callback with `BARE_OPTIONAL_SESSION`. When it returns `BARE_UNAUTHENTICATED`, the handler runs with no actor and no CSRF token. Any other error, such as a database outage, stops the request as on a session route. After a successful guard, unsafe methods need the CSRF token and the `.authorized` layer runs, as on `BARE_SESSION`. Responses stay `private, no-store` either way, since the content depends on the cookie.

## How a session works

After sign-in, give the browser an opaque random token and store its digest, local user ID, expiry and CSRF secret in SQLite. On each protected request, look up the digest and check expiry. On logout, revoke the session and expire the cookie. Rotate it after a sensitive change such as linking an identity. The next authorization check sees a revoked session, while a request already authorized can finish.

`bare_response_cookie()` sets a host-only cookie with `Path=/`, `HttpOnly` and `SameSite=Lax`. Set its `secure` argument to true on HTTPS. Use `bare_request_cookie()` to read it. [Session and cookie declarations](../include/bare_session.h) · [Request and response API](../include/bare.h)

## Protect a browser write

The browser attaches the session cookie automatically. Enable CSRF checks to require proof that a write came from a page that knew the session's token. Put `{{{csrf_field}}}` inside an HTML or htmx form.

```html
<form method="post">
  {{{csrf_field}}}
  <label>Title <input name="title" value="{{title}}" required></label>
  <button type="submit">Save</button>
</form>
```

The HTML renderer inserts a hidden input named `csrf`. On POST, PUT, PATCH or DELETE, bare checks it against the verified session before the route layers and handler run. A missing or incorrect token returns 403. The server also checks the origin of cookie-authenticated writes. Form contracts can declare just the fields the service needs, such as `title`. Keep resource authorization in the shared service.

URL-encoded and multipart forms can submit the hidden input. For JSON or raw uploads from a session-authenticated page, send `X-CSRF-Token` using the verified token from `bare_request_csrf()`. If the header is present, bare verifies that value. Bearer-token routes, public routes and safe methods use their normal access rules. [Multipart and raw upload guide](connections.md)

### Enable the check in your own app

Set `.protect_session_writes = true` on `bare_app`. In your authorization callback, call the following after successfully loading the session, then propagate the returned status.

```c
bare_status status = bare_request_set_csrf(request,
    (bare_str){session.csrf, BARE_SECRET_LENGTH});
```

If you're replacing manual checks, wire the guard and switch templates first. Then remove the redundant token checks and `csrf` fields from form contracts. Keep the provider's sign-in correlation and login controls on public sign-in routes. [Session API](../include/bare_session.h)

<div id="use-sessions-in-a-different-app" aria-hidden="true"></div>

## Store and revoke sessions

Add `BARE_SESSION_SCHEMA` to a migration and implement your app's authorization callback. It can read the cookie, digest the token with `bare_secret_digest()` and load the record with `bare_session_read()`. Prepare a new session with `bare_session_prepare()`, store it with `bare_session_create()` in your transaction, and send the raw token only after the commit. Use `bare_session_revoke()` for logout or rotation. The schema requires a user ID and works without workspace tables. Store application state such as user preferences in app-owned records. [Session API](../include/bare_session.h)

[See a session-protected form in the team starter](issue-editor.md#follow-the-edit-in-a-browser)
