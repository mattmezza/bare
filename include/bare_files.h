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

#endif
