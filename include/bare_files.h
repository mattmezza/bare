#ifndef BARE_FILES_H
#define BARE_FILES_H

#include "bare.h"
#include "bare_drivers.h"

/* Read a spooled raw body on the request worker. Views and the upload file
 * belong to the request. A caller must explicitly publish any durable file. */
size_t bare_upload_size(const bare_request *);
bare_status bare_upload_read(const bare_request *, size_t offset, char *, size_t capacity, size_t *read);
bare_status bare_upload_to_blob(bare_request *, const bare_blob_driver *, bare_str key);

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
