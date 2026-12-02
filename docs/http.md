# HTTP and middleware

Declare each route with its method, pattern, access mode and handler. Keep a binder's input and the response contract separate. An API route's declarations feed both validation and OpenAPI.

Patterns use named segments such as `/workspaces/{workspace_id}/issues/{issue_id}`. Startup rejects ambiguous same-method patterns. An explicit HEAD route takes precedence over the corresponding GET. A fallback HEAD runs the GET handler and sends headers only. OPTIONS and 405 responses advertise the valid methods with `Allow`.

```sh
bare explain route GET '/workspaces/{workspace_id}/issues/{issue_id}' --json
./build/app openapi
```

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

Responses with session or identity data default to private storage policy. Protect JSON and HTML with the same tenant and resource predicates.

API errors from route dispatch use `{"error":{"status":422}}` with the matching HTTP status. OpenAPI describes this shared envelope. The server also uses it for admission and upload policy failures. Malformed HTTP may be rejected by the protocol parser before an application route exists. Use the `X-Request-Id` response header on dispatched requests to correlate failures with server logs.

Use the [checked binding API](validation.md) when a client needs field-level 422 feedback.
