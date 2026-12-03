---
description: Generate bounded PNG thumbnails in a job worker and keep attachment approval in application policy.
---

# Attachment review and previews

Keep newly uploaded originals private until your service approves them. After approval, a job can read the original and make a small PNG without source metadata. Apply the same access checks to both downloads.

## Generate a thumbnail

Enable image processing with `bare build --images` or `bare build --profile static --images`. The native build needs the libpng and libjpeg-turbo development packages. `app version --json` shows which decoders the build contains.

In the job worker, open the original as a regular file and set the limits you can afford. Keep the caller-owned file descriptor open through the call.

```c
const bare_thumbnail_options options = {
    .edge = 192,
    .max_pixels = 12000000,
    .max_source = 8 * 1024 * 1024,
    .max_output = 192 * 1024,
};
bare_thumbnail thumbnail;
bare_status status = bare_image_thumbnail(fd, &options, &thumbnail);
```

On success, save or use `thumbnail.png` before calling `bare_thumbnail_destroy(&thumbnail)`. The helper accepts non-interlaced PNG and sequential JPEG. Unsupported formats return `BARE_NOT_FOUND`, malformed files return `BARE_BAD_INPUT`, and limits return `BARE_TOO_LARGE`. Close the original descriptor when the job is done. [Image API](../include/bare_image.h)

## Keep review in the application

Check that an approval still refers to the same upload. Record the decision and enqueue thumbnail generation in one transaction. Decode outside the transaction, then confirm the original is still current before publishing a preview. Set a size or count limit on stored derivatives as well as on each decode.

<div id="enable-the-workflow" aria-hidden="true"></div>
<div id="review-a-quarantined-original" aria-hidden="true"></div>
<div id="read-the-derivative" aria-hidden="true"></div>

[Try the complete upload and approval workflow](team-files.md#enable-the-workflow) · [HTTP and job fixture](../tools/attachment_smoke.py)
