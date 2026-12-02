#ifndef BARE_DEBUG_H
#define BARE_DEBUG_H

#include "bare.h"

/* Diagnostics contain route patterns, timings and lifecycle results. No
 * concrete paths, headers, query parameters, body bytes or actor data. */
typedef struct {
    uint64_t id, receive_ms, queue_ms, handler_ms, send_ms;
    bare_method method;
    int status; /* Zero if disconnected before a response. */
    bool cancelled;
    char route[160];
    char trace_id[33]; /* Present when this request is sampled for export. */
} bare_trace;

/* Copy newest-first into caller memory. An empty snapshot means diagnostics
 * are disabled or no requests have completed. Protect any exposed view. */
size_t bare_server_traces(bare_server *, bare_trace *, size_t capacity);
size_t bare_request_traces(const bare_request *, bare_trace *, size_t capacity);

#endif
