---
description: Build SQLite-backed web applications and JSON APIs in C. Deploy a static Linux executable or embed libbare in a native host.
---

## A route is ordinary C

Declare the method, URL, access mode and handler. The server owns sockets and dispatches ordinary handlers to a bounded worker pool. This pattern is used in the runnable [embedded example](../examples/embedded/main.c).

```c
static bare_response *hello(bare_request *request)
{
    return bare_reply(request, 200, "text/plain", BARE_STR("Hello from bare"));
}

static const bare_route route = {
    .method = BARE_GET,
    .path = "/",
    .access = BARE_PUBLIC,
    .handler = hello,
};
```

The [quick start](quickstart.md) shows a complete authenticated request. The [team starter](../starters/team) adds server-rendered pages, typed JSON, an operator console, durable SQLite jobs, and a shared policy for HTML and API requests.

## Follow a request through bare

1. **Receive.** The reactor accepts a connection and receives bounded headers and a body.
2. **Authorize and bind.** The worker resolves the route and checks access. The handler turns request data into a typed record using a generated binder.
3. **Run the service.** Application code reads or updates scoped data through a SQLite transaction. It can enqueue a job in that same transaction.
4. **Reply.** The handler returns HTML, JSON, or another response. The reactor handles sending and streaming.

See [HTTP and middleware](http.md) for request handling, [input validation](validation.md) for a worked example, and [performance and memory](performance.md) for measured runtime costs.
