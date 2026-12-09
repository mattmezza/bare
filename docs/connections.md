# File transfers and WebSockets

Use bounded, disk-backed uploads for files that exceed the normal request body limit. Use WebSockets when the application needs two-way messages, or SSE for one-way notifications such as development reloads.

## Receive an upload

Set `.spool_body = true` on a POST, PUT or PATCH route. Configure `.upload_directory` on the server with an existing private directory owned by the service user. Requests supply a `Content-Length`. When an upload has an Origin header, it must match the configured origin. Loopback and browser cookie writes always require it, except that a [machine route](http.md#accept-a-webhook-or-script-write) accepts an upload with neither Origin nor Cookie. The server checks the per-upload byte limit and the number of active spool slots before storing bytes. Configure a volume or filesystem quota alongside the server limits.

The handler runs on a request worker after the body arrives. Use `bare_upload_size` and `bare_upload_read` for bounded reads, or `bare_upload_to_blob` to pass the body to a local or S3 blob driver. The request owns the temporary file and closes it after the worker returns. Apply application authorization and content checks before publishing durable data. The raw-body API accepts a single file per request. Use a separate metadata contract for names, media types or application fields.

## Receive a native multipart form

Set `enctype="multipart/form-data"` on the HTML form and enable spooling on its POST route. Parse the bounded form, then look up its file by field name.

```c
const bare_multipart *form;
bare_status status = bare_multipart_parse(request, 3, &form);
if (status != BARE_OK) return bare_error(request, status);

const bare_part *upload = bare_multipart_field(form, "upload");
if (!upload) return bare_error(request, BARE_BAD_INPUT);
```

Read text fields into small caller-owned buffers with `bare_part_read()`. After authorization, CSRF and content checks, call `bare_part_to_blob(upload, driver, storage_key)` with an app-chosen key to save the file.

The parser uses an 8 KiB scratch window and stores offsets into the existing body. The caller sets the part limit, with a maximum of 32 unique field names and a 2 KiB header block per part. Ordinary browser forms use a flat sequence of parts. Repeated names, nested parts, transfer encodings, and MIME preambles and epilogues are rejected. Size `.spool_max_bytes` for the whole envelope and check individual file sizes in the handler. Filenames and media types supplied by the browser are untrusted metadata. [File API](../include/bare_files.h)

## Send a download

Enable `.file_io` and open a regular file after checking workspace and resource access. Pass the descriptor to `bare_file_reply`. It consumes the descriptor on success and failure. Downloads support HEAD, a single byte range, `If-Range` and exact `If-None-Match` when the handler supplies an ETag. Keep the contents immutable while a response is active. Pass a safe attachment display name and serve user-provided content as `application/octet-stream` by default.

Disk reads and writes use a separate server thread. Connection, deadline and buffer limits still apply. See the public [file API](../include/bare_files.h) and the real-socket tests. [Runtime tests](../tests/runtime.c)

### Send a stored object

Use `bare_blob_reply` when the bytes live behind a blob driver. Pass the size, media type and ETag that the app stored when it saved the object.

```c
return bare_blob_reply(request, &app->blobs, key, &(bare_blob_reply_options){
    .size = file.size,
    .content_type = file.media_type,
    .etag = file.etag,
});
```

The rules for HEAD, `Range`, `If-Range` and `If-None-Match` match `bare_file_reply`. A local blob driver sends the stored file directly. For S3 and other remote drivers, configure `.upload_directory`. bare fetches the bytes during the handler, within the request deadline, into an unlinked temporary file there. A range request fetches at most `.max_window` bytes (1 MiB by default) from the requested start. It replies `206` with that window's `Content-Range`, so a video player seeking in a large object downloads only the part it plays and then asks for the next part. A request without `Range` fetches the whole object. HEAD, `304` and `416` replies fetch nothing. If the fetched bytes disagree with `.size`, the reply is a server error.

A custom driver can add `.get_range` to support windows. Without it, bare ignores `Range` and sends the full object. [File API](../include/bare_files.h) · [Driver contract](../include/bare_drivers.h)

<div id="manage-files-in-the-team-starter" aria-hidden="true"></div>

[Try upload and download in a complete app](team-files.md#upload-and-download-a-file)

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

To try the echo protocol on loopback, run the [native embedding example](embedding.md). The handler uses close code `1013` when its outbound queue fills. [Embedded sample](../examples/embedded/main.c) · [Close code registry](https://www.iana.org/assignments/websocket/websocket.xhtml#close-code-number)
