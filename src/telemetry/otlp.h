#ifndef BARE_OTLP_INTERNAL_H
#define BARE_OTLP_INTERNAL_H
#include "bare_trace.h"
char *bare_otlp_json(const char *, const bare_span_record *, size_t count, size_t *length);
bool bare_otlp_success(bare_str body);
#endif
