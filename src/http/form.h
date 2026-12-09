#ifndef BARE_FORM_INTERNAL_H
#define BARE_FORM_INTERNAL_H

#include "bare.h"

/* The server's max_body (at most 1 MiB) is the effective limit; this backstops bare_test_request. */
enum { BARE_FORM_LIMIT = 1024 * 1024 };
bool bare_form_decode(bare_str, char *output, size_t capacity, size_t *length);
bool bare_media_type(bare_str header, const char *type);
bare_status bare_verify_csrf(bare_request *);

#endif
