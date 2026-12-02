# File transfers and WebSockets

Use bounded, disk-backed uploads for files that exceed the normal request body limit. Use WebSockets when the application needs two-way messages, or SSE for one-way notifications such as development reloads.

## Receive an upload

Set `.spool_body = true` on a POST, PUT or PATCH route. Configure `.upload_directory` on the server with an existing private directory owned by the service user. Requests supply a `Content-Length`. The server checks per-upload and aggregate limits before storing bytes. Configure a volume or filesystem quota alongside the server limits.

The handler runs on a request worker after the body arrives. Use `bare_upload_size` and `bare_upload_read` for bounded reads, or `bare_upload_to_blob` to pass the body to a local or S3 blob driver. The request owns the temporary file and closes it after the worker returns. Apply application authorization and content checks before publishing durable data. The raw-body API accepts a single file per request. Use a separate metadata contract for names, media types or application fields.

## Send a download

Enable `.file_io` and open a regular file after checking workspace and resource access. Pass the descriptor to `bare_file_reply`. It consumes the descriptor on success and failure. Downloads support HEAD, a single byte range, `If-Range` and exact `If-None-Match` when the handler supplies an ETag. Keep the contents immutable while a response is active. Pass a safe attachment display name and serve user-provided content as `application/octet-stream` by default.

Disk reads and writes use a separate server thread. Connection, deadline and buffer limits still apply. See the public [file API](../include/bare_files.h) and the real-socket tests. [Runtime tests](../tests/runtime.c)

## Upgrade an authorized connection

Declare a GET route with its ordinary access policy. Its handler can call `bare_websocket` as follows.

```c
static void echo(bare_ws *socket, void *context, bare_ws_message_type type, bare_str message)
{
    (void)context;
    if (bare_ws_send(socket, type, message) == BARE_BUSY)
        (void)bare_ws_close(socket, 1013);
}

static bare_response *upgrade(bare_request *request)
{
    return bare_websocket(request, &(bare_websocket_options){
        .subprotocol = "echo.v1", .message_bytes = 4096, .message = echo,
    });
}
```

Upgrade happens after the route guard returns. Browser handshakes with cookies must supply the configured origin. Require an application credential on private routes. The reactor calls `open`, `message`, `tick` and `close` serially. Keep callbacks short and nonblocking. Copy borrowed message bytes before passing them to a separately managed worker. Pass request-owned context if it only needs to live until close. Queue capacity, idle timeout and connection limits are per instance. [WebSocket API](../include/bare_websocket.h)
