---
description: Add a route, inspect a JSON API, and apply middleware or return errors in bare.
---

<div id="http-and-middleware" aria-hidden="true"></div>

# Routes, middleware and errors

In bare, a route declares its method, path, access rule and C handler. Start with a public route, then use a typed contract and a named access rule when your endpoint touches application data.

## Add a route

To try this in a generated project, put the handler before `static const bare_route routes[]` in `routes.c`.

```c
static bare_response *hello(bare_request *request)
{
    return bare_reply(request, 200, "text/plain", BARE_STR("Hello from bare"));
}
```

Add this entry to the `routes` array.

```c
{.method = BARE_GET, .path = "/hello", .access = BARE_PUBLIC,
 .handler = hello, .source = BARE_SOURCE},
```

`bare dev` recompiles the app after you save. In another terminal, `curl -fsS http://127.0.0.1:8080/hello` should print `Hello from bare`. Run `bare check` after changing route declarations.

| Route access | Use it for |
| --- | --- |
| `BARE_PUBLIC` | A route available to anyone, such as liveness |
| `BARE_SESSION` | A browser route for a signed-in user |
| `BARE_WORKSPACE_MEMBER` | A browser route under a workspace that requires current membership |
| `BARE_API_TOKEN` | A route whose caller supplies a bearer credential |

Patterns use named segments such as `/teams/{team_id}/reports/{report_id}`. A generated binder can read those values directly into a record. Startup rejects ambiguous same-method patterns and missing access modes. An explicit HEAD route takes precedence over the corresponding GET. A fallback HEAD runs the GET handler and sends headers only. OPTIONS and 405 responses advertise the valid methods with `Allow`.

## Link to a named route

Give a route a unique `.name`, then use that name to link or redirect to it. Changing the route's path then updates every caller that builds the URL from its name. Set `.name = "reports.show"` on the route at `/teams/{team_id}/reports/{report_id}`. Pass the app configuration and the values to substitute.

```c
const bare_url_param path[] = {
    {"team_id", BARE_STR("acme")},
    {"report_id", BARE_STR("monthly")},
};
const bare_url_param query[] = {{"from", BARE_STR("my reports")}};
char url[128];
bare_status status = bare_url_for(&app, "reports.show", &(bare_url_options){
    .path = path, .path_count = 2, .query = query, .query_count = 1,
}, url, sizeof(url), NULL);
```

Include `bare_url.h`. This returns `/teams/acme/reports/monthly?from=my%20reports`. Pass raw values and let bare escape them. The router decodes a path parameter once, then the input contract still decides which values are valid. Use the URL in an escaped HTML attribute or pass it to `bare_redirect()` after checking the status.

For an email or job, set `.absolute = true` and configure `bare_app.public_origin`. The same call runs from a request handler or a worker. Absolute links use the configured origin. `bare explain route GET '/teams/{team_id}/reports/{report_id}' --json` reports the route's name. [Public API](../include/bare_url.h) · [Round-trip tests](../tests/runtime.c)

## Inspect a JSON endpoint

Set `.api = true` and give the route its input and output contracts. For a room update using the [validation example](validation.md), the entry in your route table looks like this.

```c
{
    .method = BARE_PATCH,
    .path = "/api/rooms/{room_id}",
    .access = BARE_API_TOKEN,
    .api = true,
    .input = &room_update_spec,
    .output = &room_view_spec,
    .handler = update_room,
    .source = BARE_SOURCE,
},
```

The guard verifies the credential before the handler runs. The handler binds input, calls your service and returns the permitted fields with `bare_json(request, &room_view_spec, &room)`. Here `room_view` is a separate output contract declared by your app. bare uses the same route and contracts to produce OpenAPI.

```sh
bare explain route PATCH '/api/rooms/{room_id}' --json
./build/app openapi
```

Use the declared pattern with braces when inspecting a route. [Contract API](../include/bare_contract.h)

## Request layers

Include `bare_middleware.h` to compose middleware. An application layer can inspect the matched route and decorate errors. A route layer runs only after successful authorization. Entered layers finish in reverse order, including when a layer produces an early response.

```c
const bare_security_options web = {
    .content_security_policy = "default-src 'self'; frame-ancestors 'none'",
};
bare_layer layers[] = {bare_security_headers(&web)};
bare_app app = {
    .routes = routes,
    .route_count = sizeof(routes) / sizeof(*routes),
    .layers = layers,
    .layer_count = sizeof(layers) / sizeof(*layers),
};
```

Keep the options and arrays alive until stop completes. The app's `authorize` callback derives trusted identity. Resource policies belong in the service so calls through HTTP and the host use the same rules.

- **Security headers.** Add frame, referrer and browser permissions policies. Set a CSP that matches the application's actual scripts and styles. Enable HSTS only for an HTTPS origin.
- **CORS.** Install an exact allowed origin at app scope. Include specific methods and request headers. Cookies and form writes still require same-origin protection. Cross-origin mutations require a route with bearer authorization.
- **Rate limits.** Open a bounded limiter and attach its layer. The default key is the immediate peer. Set `.authorized` to run an app layer after the guard and derive its key from a verified actor. Use edge limits for traffic before authorization. An exhausted window returns 429 with `Retry-After`. [Per-actor limits](rate-limits.md)

Responses with session or identity data default to private storage policy. Protect JSON and HTML with the same tenant and resource predicates. [Sessions and CSRF](sessions.md)

## Return an error

Return `bare_error(request, status)` to map a service error to HTTP. For example, `BARE_NOT_FOUND` returns HTTP 404 with `{"error":{"status":404}}`. OpenAPI describes the shared envelope. Use `bare_validation_error()` for field-level 422 feedback. [Checked binding](validation.md#bind-and-return-field-errors)

The server also uses the JSON envelope for admission and upload policy failures. The protocol parser can reject malformed HTTP before route dispatch. On dispatched requests, find `X-Request-Id` in the response headers and use it to locate the matching log entry. [Debug a request](development.md#debug-a-running-request-or-job)
