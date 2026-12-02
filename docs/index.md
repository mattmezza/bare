---
description: Build SQLite-backed web applications and JSON APIs in C. Deploy a static Linux executable or embed libbare in a native host.
---

## Find a guide

| I want to… | Start here |
| --- | --- |
| Run the starter and make my first request | [Quick start](quickstart.md) |
| Add an endpoint or inspect an API | [Routes, middleware and errors](http.md) |
| Edit a record from both a browser form and JSON | [Build an issue editor](issue-editor.md) |
| Sign users in and protect forms | [Sessions and CSRF](sessions.md) |
| Run work in the background or on a schedule | [Jobs and scheduling](jobs.md) |
| Find out why a request failed | [Debug a running request](development.md#debug-a-running-request-or-job) |
| Deploy and monitor a Linux service | [Deployment and recovery](deployment.md) |

## A route is ordinary C

Declare the method, URL, access mode and handler. Add this handler and entry to the generated app's route table by following the [route guide](http.md#add-a-route).

```c
static bare_response *hello(bare_request *request)
{
    return bare_reply(request, 200, "text/plain", BARE_STR("Hello from bare"));
}

static const bare_route route = {
    .method = BARE_GET,
    .path = "/hello",
    .access = BARE_PUBLIC,
    .handler = hello,
};
```

The team starter includes server-rendered pages, typed JSON, durable SQLite jobs and a shared access policy for HTML and API requests. [Starter source](../starters/team)

## Follow a request through bare

1. **Receive.** The reactor accepts a connection and receives bounded headers and a body.
2. **Authorize and bind.** The worker resolves the route and checks access. The handler turns request data into a typed record using a generated binder.
3. **Run the service.** Application code reads or updates scoped data through a SQLite transaction. It can enqueue a job in that same transaction.
4. **Reply.** The handler returns HTML, JSON, or another response. The reactor handles sending and streaming.

For thread ownership and shutdown, see [request ownership](architecture.md#request-ownership). For measured latency and RSS, see [performance and memory](performance.md).
