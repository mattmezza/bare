# File transfers and WebSockets

Use bounded, disk-backed uploads for files that exceed the normal request body limit. Use WebSockets when the application needs two-way messages, or SSE for one-way notifications such as development reloads.

## Receive an upload

Set `.spool_body = true` on a POST, PUT or PATCH route. Configure `.upload_directory` on the server with an existing private directory owned by the service user. Requests supply a `Content-Length`. When an upload has an Origin header, it must match the configured origin. Loopback and browser cookie writes always require it. The server checks the per-upload byte limit and the number of active spool slots before storing bytes. Configure a volume or filesystem quota alongside the server limits.

The handler runs on a request worker after the body arrives. Use `bare_upload_size` and `bare_upload_read` for bounded reads, or `bare_upload_to_blob` to pass the body to a local or S3 blob driver. The request owns the temporary file and closes it after the worker returns. Apply application authorization and content checks before publishing durable data. The raw-body API accepts a single file per request. Use a separate metadata contract for names, media types or application fields.

## Receive a native multipart form

Set `enctype="multipart/form-data"` on the HTML form and enable spooling on its POST route. Use `bare_multipart_parse(request, 3, &form)` to validate the envelope, `bare_multipart_field(form, "upload")` to find the file, and `bare_part_to_blob` to publish an authorized part. Read text fields into small caller-owned buffers with `bare_part_read`. Apply CSRF and application validation before writing anything durable.

The parser uses an 8 KiB scratch window and stores offsets into the existing body. The caller sets the part limit, with a maximum of 32 unique field names and a 2 KiB header block per part. Ordinary browser forms use a flat sequence of parts. Repeated names, nested parts, transfer encodings, and MIME preambles and epilogues are rejected. Size `.spool_max_bytes` for the whole envelope and check individual file sizes in the handler. Filenames and media types supplied by the browser are untrusted metadata. [File API](../include/bare_files.h) · [Starter handler](../starters/team/files.c)

## Send a download

Enable `.file_io` and open a regular file after checking workspace and resource access. Pass the descriptor to `bare_file_reply`. It consumes the descriptor on success and failure. Downloads support HEAD, a single byte range, `If-Range` and exact `If-None-Match` when the handler supplies an ETag. Keep the contents immutable while a response is active. Pass a safe attachment display name and serve user-provided content as `application/octet-stream` by default.

Disk reads and writes use a separate server thread. Connection, deadline and buffer limits still apply. See the public [file API](../include/bare_files.h) and the real-socket tests. [Runtime tests](../tests/runtime.c)

## Manage files in the team starter

Uploads can start in quarantine. The optional worker can create private PNG previews after review. [Attachment review and previews](attachments.md)

Create a private directory and set `BARE_FILE_DIR` when starting the app. The app stores files on that volume and metadata in SQLite. Set `BARE_UPLOAD_DIR` to use a separate temporary volume. Uploads accept one nonempty file up to 8 MiB. Keep both volumes private and back up the file directory together with SQLite while writes are stopped. An interruption between file publication and the metadata commit can leave unreferenced bytes. If storage cleanup reports an error, compare storage keys against `workspace_files` with writes stopped before removing any orphan.

```sh
install -d -m 700 files
BARE_FILE_DIR="$PWD/files" ./build/app serve
```

Sign in and select **Files** on the workspace issue list. Enter a file identifier, choose a file, and select **Upload file**. The native form works with JavaScript disabled and submits the session's CSRF token alongside the file. The app streams it into the same spool as API uploads. Members can download attachments. The author, a workspace admin, or a workspace owner can delete one. Both entry points recheck membership in the storage transaction. [Browser test](../tools/browser/team.mjs)

For automation, use a workspace bearer token and the configured origin. This example assumes a bootstrap user with ID `1` in `demo`.

```sh
token=$(./build/app token demo 1)
origin=http://127.0.0.1:8080
files="$origin/api/workspaces/demo/files"
curl -fsS -X PUT -H "Authorization: Bearer $token" -H "Origin: $origin" \
  -H 'Content-Type: application/octet-stream' --data-binary @report.pdf "$files/report"
curl -fsS -H "Authorization: Bearer $token" "$files?limit=10"
curl -fsS -H "Authorization: Bearer $token" "$files/report/download" -o copy.pdf
```

GET on a file ID returns JSON metadata. Append `/download` for bytes. Use `after` with the last ID for the next list page. File IDs are immutable until deleted, and a PUT for an existing ID returns 409. The author or a workspace admin or owner can delete the file. Registered contracts describe the binary request and response types in `/openapi.json`.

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

The embedded sample serves this echo protocol at `/ws`. Send its bearer credential in `Authorization`, offer `echo.v1` and connect from a native WebSocket client. The example uses close code `1013` when its outbound queue fills. [Embedded sample](../examples/embedded/main.c) · [Close code registry](https://www.iana.org/assignments/websocket/websocket.xhtml#close-code-number)
