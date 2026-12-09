#ifndef BARE_FILES_H
#define BARE_FILES_H

#include "bare.h"
#include "bare_drivers.h"

/* Read a spooled raw body on the request worker. Views and the upload file
 * belong to the request. A caller must explicitly publish any durable file. */
size_t bare_upload_size(const bare_request *);
bare_status bare_upload_read(const bare_request *, size_t offset, char *, size_t capacity, size_t *read);
bare_status bare_upload_to_blob(bare_request *, const bare_blob_driver *, bare_str key);

typedef struct bare_multipart bare_multipart;
typedef struct bare_part bare_part;

/* Parse a complete multipart/form-data body on the request worker, using a
 * bounded scratch buffer. Use .spool_body on routes that accept large forms.
 * The parser accepts up to max_parts (1–32) with unique names. Returned parts
 * and metadata belong to the request. No part is published by parsing. */
bare_status bare_multipart_parse(bare_request *, size_t max_parts, const bare_multipart **);
const bare_part *bare_multipart_field(const bare_multipart *, const char *name);
size_t bare_multipart_count(const bare_multipart *);
bare_str bare_part_filename(const bare_part *);
bare_str bare_part_content_type(const bare_part *);
size_t bare_part_size(const bare_part *);
/* Reads up to capacity bytes into caller-owned storage, including binary data.
 * Filename and media type are client claims. Choose blob keys independently. */
bare_status bare_part_read(const bare_part *, size_t offset, char *, size_t capacity, size_t *read);
bare_status bare_part_to_blob(const bare_part *, const bare_blob_driver *, bare_str key);

typedef struct {
    const char *content_type; /* Defaults to application/octet-stream. */
    const char *attachment;   /* Optional display filename, never a filesystem path. */
    const char *etag;         /* Optional quoted strong ETag supplied by the app. */
} bare_file_options;

/* Consumes a readable regular file descriptor on every return path. Call on a
 * request worker after authorization. Supports HEAD, one byte range, If-Range
 * and matching If-None-Match. Keep the inode contents immutable during send. */
bare_response *bare_file_reply(bare_request *, int fd, const bare_file_options *);

typedef struct {
    size_t size;              /* Stored object size from app metadata. Ignored for local blobs. */
    const char *content_type; /* As in bare_file_options. */
    const char *attachment;
    const char *etag;
    size_t max_window;        /* Most bytes fetched for one range. Defaults to 1 MiB. */
} bare_blob_reply_options;

/* Reply with a stored object on a request worker after authorization, with
 * the same HEAD, Range, If-Range and If-None-Match rules as bare_file_reply.
 * Local blobs are sent from their file. Other drivers fetch synchronously
 * within the request deadline into an unlinked file in the server's
 * upload_directory, which they require. A range fetches only its window from
 * the start of the requested bytes and replies 206 with the window's
 * Content-Range, so clients ask again for the rest. Without Range, or when the
 * driver has no get_range, the full object is fetched. HEAD, 304 and 416
 * fetch nothing. Bytes that disagree with size fail with a 5xx reply. */
bare_response *bare_blob_reply(bare_request *, const bare_blob_driver *, bare_str key,
                               const bare_blob_reply_options *);

#endif
