#ifndef BARE_URL_INTERNAL_H
#define BARE_URL_INTERNAL_H

#include "bare.h"

bool bare_origin_valid(const char *);
bool bare_url_unreserved(unsigned char);
bool bare_path_segment_decode(bare_str, char *output, size_t *length);
int bare_hex_digit(unsigned char);

#endif
