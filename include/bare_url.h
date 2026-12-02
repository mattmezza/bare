#ifndef BARE_URL_H
#define BARE_URL_H

#include "bare.h"

typedef struct {
    const char *name;
    bare_str value;
} bare_url_param;

typedef struct {
    const bare_url_param *path, *query;
    size_t path_count, query_count;
    bool absolute;
} bare_url_options;

/* Build a URL from a named route in a validated app on the caller's thread. Pass raw values.
 * Each placeholder needs one path value. Query pairs keep the supplied order
 * and may repeat. Path values cannot contain slashes, backslashes, control
 * bytes or be empty, "." or "..". Absolute URLs use app->public_origin.
 * Caller owns the buffer. On success it is NUL-terminated and out borrows it
 * (out may be NULL). The relative target is limited to 4096 encoded bytes. */
bare_status bare_url_for(const bare_app *, const char *name, const bare_url_options *,
                         char *buffer, size_t capacity, bare_str *out);

#endif
