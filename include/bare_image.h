#ifndef BARE_IMAGE_H
#define BARE_IMAGE_H
#include "bare.h"

typedef struct {
    unsigned edge;       /* Maximum preview dimension, 1–512 pixels. */
    uint64_t max_pixels; /* Maximum source pixel count, 1–24 million. */
    size_t max_source;   /* Maximum compressed file size, 1–32 MiB. */
    size_t max_output;   /* Maximum encoded PNG size, 1–2 MiB. */
} bare_thumbnail_options;

typedef struct {
    unsigned width, height;
    bare_str png;
} bare_thumbnail;

/* Opt-in IMAGES=1 build. Run on a dedicated job worker. Reads a regular file
 * starting at offset zero and changes its offset. Caller retains the descriptor
 * and owns the returned PNG, which has no source metadata. Unsupported formats
 * return BARE_NOT_FOUND, malformed images BARE_BAD_INPUT, and limit overruns
 * BARE_TOO_LARGE. The result is cleared on failure. Use a fresh result per call. */
bare_status bare_image_thumbnail(int fd, const bare_thumbnail_options *, bare_thumbnail *);
void bare_thumbnail_destroy(bare_thumbnail *);
const char *bare_png_version(void);  /* NULL when omitted from the build. */
const char *bare_jpeg_version(void);

#endif
