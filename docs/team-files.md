---
description: Upload, review and download an attachment in the team starter, then verify its private image preview.
---

# Manage attachments in the team starter

Use the workspace from the [team starter tour](team-starter.md). These are the sample application's storage, review and delivery policies. To add uploads or thumbnails to a different app, use the [file transfer](connections.md) and [image processing](attachments.md) APIs.

## Upload and download a file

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

## Enable the workflow

Set up a [private blob directory](#upload-and-download-a-file) or [S3 bucket](deployment.md#use-smtp-and-s3-in-a-generated-app). Review works without the image codecs. For previews, install the patched libpng and libjpeg-turbo development packages or use the optional musl build.

```sh
bare build --images
# For a static build, use bare build --profile static --images.
export BARE_ATTACHMENT_REVIEW=1
export BARE_ATTACHMENT_THUMBNAILS=1
app=./build/app
"$app" migrate apply
"$app" serve
```

The static command places the executable at `./build/static/app`. Use that path in place of `./build/app` when running it. Use the same storage and attachment settings on the web process and worker. Add `--network` if the app uses S3. On CI and supported development systems, install `libpng-dev` and the equivalent libjpeg-turbo package. `app version --json` reports the enabled decoder versions.

## Review a quarantined original

```sh
./build/app attachments list demo
# Copy the file's review ID from column two.
umask 077
./build/app attachments inspect demo photo "$review_id" > ./quarantine-file
./build/app attachments approve demo photo "$review_id"
./build/app worker --once
```

Send the inspected copy to your approved document scanner or review procedure before marking it approved. Use `reject` with the same arguments to keep it out of delivery. The review ID identifies the immutable upload. If a file is deleted and a different one takes its name, the old ID cannot approve the replacement. The operator audit records approvals and rejections. Rejected originals still count against the workspace's upload quota and can be deleted from the normal file list.

## Read the derivative

Approval enqueues the job in the same transaction as the state change. The job reads from local storage or S3 outside the writer transaction. PNG and sequential JPEG are decoded into a bounded scanline buffer, resized to at most 192 pixels on the longest edge, and re-encoded as PNG without source metadata. The starter supports non-interlaced PNG and sequential JPEG and reports other inputs, corrupt files and dimension-limit failures as `unsupported`. The original stays available after approval. Preview metadata also reports `none`, `queued`, `ready` or `capacity`.

SQLite stores the derived preview with a 192 KiB limit per file and a cap of 64 per workspace and 512 for the database. Removing an attachment removes its derivative. The worker can safely redeliver the job after a lost acknowledgement. A workspace member can view the generated image in the file list. API clients use `GET /api/workspaces/{workspace_id}/files/{file_id}/preview`, which supports HEAD, a single byte range and ETag conditions.
