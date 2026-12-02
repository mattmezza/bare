---
description: Quarantine workspace uploads and use a bounded background worker to normalize approved images into safe PNG previews.
---

# Attachment review and previews

Use review when uploads should remain private until an operator has inspected them. With review enabled, new uploads go directly into private storage and their metadata says `pending`. Both browser and API download routes hide the bytes. Existing files keep their earlier access state. An approved original is delivered as a download and a generated preview is served as `image/png` through the same workspace policy.

## Enable the workflow

Set up a [private blob directory or S3 bucket](connections.md#manage-files-in-the-team-starter). Review works without the image codecs. For previews, install the patched libpng and libjpeg-turbo development packages or use the optional musl build.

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

For a custom job, call `bare_image_thumbnail(fd, &options, &image)` on a regular file using explicit input, pixel and output limits. The returned view belongs to the result. Release it with `bare_thumbnail_destroy()`. Keep file review as a separate application decision. [Public image API](../include/bare_image.h) · [Starter attachment service](../starters/team/attachments.c) · [HTTP and job fixture](../tools/attachment_smoke.py)
