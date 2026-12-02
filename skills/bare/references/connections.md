# Work with files, sockets or traces

Use the starter's [file routes](../../../starters/team/files.c) as the reference for tenant-scoped binary REST. Declare `.spool_body = true` for an explicitly sized upload, configure a private upload directory, and keep app metadata in a separate contract. Use `bare_upload_to_blob` on the authorized request worker. Publish bytes before committing the metadata and clean up on a failed transaction. For downloads, pass an opened descriptor to `bare_file_reply` after authorization. [File API](../../../include/bare_files.h)

For browser forms, give the form `enctype="multipart/form-data"` and parse with `bare_multipart_parse` on the worker. Validate the text parts and CSRF token, then save the file with `bare_part_to_blob`. The team starter's `web_file_form` shows the full flow. [Multipart guide](../../../docs/connections.md#receive-a-native-multipart-form)

Verify from the framework checkout.

```sh
make -C starters/team BUILD="$PWD/build/team" BARE_LIB_DIR="$PWD/build" test
python3 tools/file_smoke.py build/team/app
```

Follow the [embedded echo route](../../../examples/embedded/main.c) for an authorized WebSocket upgrade. Use nonblocking reactor callbacks and handle `BARE_BUSY` from `bare_ws_send`. Verify the transport with `make test` from the framework. Configure `BARE_ADMIN=1` and grant an existing local account with `app admin grant USER_ID` to inspect counters, jobs and redacted request history. [Operator console](../../../docs/operations.md)
