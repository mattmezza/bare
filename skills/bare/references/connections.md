# Work with files, sockets or traces

Use `bare_asset_reply` for files embedded by the build. Each static representation supports up to 16 MiB. Serve versioned asset URLs with immutable caching. [Asset embedding](../../../docs/html.md#serve-css-and-scripts)

Use the starter's [file routes](../../../starters/team/files.c) as the reference for tenant-scoped binary REST. Declare `.spool_body = true` for an explicitly sized upload, configure a private upload directory, and keep app metadata in a separate contract. Use `bare_upload_to_blob` on the authorized request worker. Publish bytes before committing the metadata and clean up on a failed transaction. For downloads, pass an opened descriptor to `bare_file_reply` after authorization. For a blob key, call `bare_blob_reply` with the stored size, media type and ETag. Remote drivers fetch only the requested range window into the upload directory. [File API](../../../include/bare_files.h)

For an authorized image or file with immutable bytes and a strong ETag, use `.private_revalidate = true` with `bare_file_reply` or `bare_blob_reply` to require authorization on every reuse while allowing a 304. A remote blob reply can return the 304 without reading object storage.

For browser forms, give the form `enctype="multipart/form-data"` and parse with `bare_multipart_parse` on the worker. Validate the text parts and CSRF token, then save the file with `bare_part_to_blob`. The team starter's `web_file_form` shows the full flow. [Multipart guide](../../../docs/connections.md#receive-a-native-multipart-form)

Verify from the framework checkout.

```sh
make -C starters/team BUILD="$PWD/build/team" BARE_LIB_DIR="$PWD/build" test
python3 tools/file_smoke.py build/team/app
```

Follow the [embedded echo route](../../../examples/embedded/main.c) for an authorized WebSocket upgrade. Use nonblocking reactor callbacks and handle `BARE_BUSY` from `bare_ws_send`. To push from a handler, job or background thread, call `bare_ws_subscribe(socket, BARE_STR("workspace:7"))` in `open` and `bare_request_publish` or `bare_server_publish` after the write commits. Give each socket its own topic, such as `user:42`, when frames differ per user. Treat `BARE_BUSY` as a full queue and expect close code `1013` for a slow client. Stop publishing threads before `bare_server_destroy`. [Topics guide](../../../docs/connections.md#push-updates-from-other-threads) Verify the transport with `make test` from the framework. Configure `BARE_ADMIN=1` and grant an existing local account with `app admin grant USER_ID` to inspect counters, jobs and redacted request history. [Operator console](../../../docs/operations.md)

## Limit verified actors

Apply migrations and configure `BARE_ACTOR_REQUESTS=120 BARE_ACTOR_WINDOW=60 BARE_ACTOR_SCOPE=account`. Use `BARE_ACTOR_SHARED=1` to share the limit across local server processes using the same SQLite database. The [starter policy](../../../starters/team/rate.c) installs `bare_rate_limit()` after the guard and uses only verified identity. Run `bare test` to verify that one actor gets 429 across instances while another can continue.

## Export a trace across the web process and worker

Build with `bare build --network` and configure `BARE_OTEL_TRACES_ENDPOINT=http://127.0.0.1:4318/v1/traces` on both processes. In an issue write, follow the [job enqueue example](../../../starters/team/issues.c) to pass `bare_request_trace(request)` as the parent. Run `python3 tools/trace_smoke.py build/team/app` on a network-enabled reference build to verify parentage, timings, redaction and collector failure handling.

## Scrape metrics and log a request event

Set `BARE_METRICS_KEY` and scrape the protected `/metrics` route. Use `BARE_LOG_LEVEL=debug|info|warn|error|off` to set the minimum severity. `bare_request_log()` adds the current request ID and sampled trace context. Use `bare_log_write()` for jobs and pass the worker span's context as shown in the [starter example](../../../starters/team/worker.c). Call `bare_prometheus()` only from an authorized operations route. Use the [combined Collector configuration](../../../config/otel-observability.yml) for all three signals. From the framework checkout, run `python3 tools/observability_smoke.py build/team/app` against a network-enabled app and Docker. [Observability guide](../../../docs/observability.md) · [Development and diagnostics](../../../docs/development.md#debug-a-running-request-or-job)

## Review files and generate thumbnails

Build with `bare build --images`, apply migrations, and set `BARE_ATTACHMENT_REVIEW=1` and `BARE_ATTACHMENT_THUMBNAILS=1`. Use `app attachments list WORKSPACE`, then `inspect` and `approve` or `reject` with the workspace, file ID and immutable review ID. Approving enqueues the preview in the same transaction. Run `app worker --once` and fetch the authorized preview. See the [attachment service](../../../starters/team/attachments.c) and verify with `python3 tools/attachment_smoke.py build/team/app` using an image-enabled reference build.
