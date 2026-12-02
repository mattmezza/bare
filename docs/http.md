---
description: Add a route, inspect a JSON API, and apply middleware or return errors in bare.
---

<div id="http-and-middleware" aria-hidden="true"></div>

# Routes, middleware and errors

In bare, a route declares its method, path, access rule and C handler. Start with a public route, then use a typed contract and a named access rule when your endpoint touches application data.

## Add a route

In the app from the [quick start](quickstart.md), put this handler before `static const bare_route routes[]` in `routes.c`.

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

| Access in the team starter | Use it for |
| --- | --- |
| `BARE_PUBLIC` | A route available to anyone, such as liveness |
| `BARE_SESSION` | A browser route for a signed-in user |
| `BARE_WORKSPACE_MEMBER` | A browser route under a workspace that requires current membership |
| `BARE_API_TOKEN` | A route whose caller supplies a bearer credential |

Patterns use named segments such as `/workspaces/{workspace_id}/issues/{issue_id}`. A generated binder can read those values directly into a record. Startup rejects ambiguous same-method patterns and missing access modes. An explicit HEAD route takes precedence over the corresponding GET. A fallback HEAD runs the GET handler and sends headers only. OPTIONS and 405 responses advertise the valid methods with `Allow`.

## Inspect a JSON endpoint

An API route sets `.api = true` and refers to named input and output contracts. The input contract lists accepted fields. The output contract governs JSON serialization and what appears in OpenAPI. In the team starter, inspect the declared API route by passing its pattern, including the braces.

```sh
bare explain route GET '/api/workspaces/{workspace_id}/issues/{issue_id}' --json
./build/app openapi
```

Follow an existing handler and its input declaration to see how it calls the same issue service as the browser. [Route table](../starters/team/routes.c) · [JSON handlers](../starters/team/api.c) · [Input validation](validation.md)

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
