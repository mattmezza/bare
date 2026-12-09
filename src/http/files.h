#ifndef BARE_HTTP_FILES_H
#define BARE_HTTP_FILES_H
#include "bare_files.h"

struct bare_file_body {
    int fd;
    size_t offset, length;
};

/* The local driver's handle when the driver is a local blob interface. */
bare_local_blobs *bare_blob_local(const bare_blob_driver *);
/* An unlinked private file in the server's upload directory, or -1. */
int bare_request_temporary_file(const bare_request *);

#endif
