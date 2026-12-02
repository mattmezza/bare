#ifndef BARE_TRACE_H
#define BARE_TRACE_H
#include "bare.h"

typedef struct { char traceparent[56]; } bare_trace_context;
typedef enum { BARE_SPAN_INTERNAL = 1, BARE_SPAN_SERVER = 2, BARE_SPAN_CONSUMER = 5 } bare_span_kind;
typedef struct {
    bare_trace_context context;
    char parent_span_id[17];
    char name[180], route[160]; /* Trusted operation and registered route, never a raw path. */
    uint64_t start_unix_ns, duration_ns, receive_ms, queue_ms, handler_ms, send_ms;
    bare_method method;
    int http_status;
    bare_span_kind kind;
    bool failed, cancelled;
} bare_span_record;
typedef struct { bare_span_record record; uint64_t monotonic_start; } bare_span;
typedef struct { uint64_t exported, dropped, failed; } bare_trace_metrics;

/* Export runs on a dedicated thread. The borrowed batch lives through its
 * synchronous callback. Bound callback time and keep its context alive until
 * close. A failed batch counts as failed and is dropped. */
typedef bare_status (*bare_trace_sink)(void *, const bare_span_record *, size_t);
typedef struct {
    bare_trace_sink export;
    void *context;
    unsigned sample_basis_points; /* 0–10000 for new roots. Trusted children inherit. */
    size_t capacity;              /* 1–512 queued spans. */
} bare_tracer_options;

bare_status bare_tracer_open(const bare_tracer_options *, bare_tracer **);
bare_trace_metrics bare_tracer_metrics(const bare_tracer *);
/* Stop producers before flushing or closing. Flush waits for queued and active
 * exports up to wait_ms. Close discards queued records and joins the active
 * callback. Only the owning host calls lifecycle functions, serially. */
bare_status bare_tracer_flush(bare_tracer *, unsigned wait_ms);
void bare_tracer_close(bare_tracer *);

/* Parse W3C version 00. Invalid input clears the output. Supply a remote
 * parent only from a configured trust boundary. An empty context starts a
 * root. Begin clears span. Ends submit a copy and never wait on the exporter. */
bool bare_trace_parse(bare_str, bare_trace_context *);
bool bare_span_begin(bare_tracer *, const char *name, bare_span_kind,
                      bare_trace_context parent, bare_span *);
void bare_span_end(bare_tracer *, bare_span *, bool failed);
bare_trace_context bare_request_trace(const bare_request *); /* Value copy for propagation. */

typedef struct {
    const char *endpoint;     /* Complete OTLP/HTTP traces URL. HTTPS or numeric IPv4 loopback HTTP. */
    const char *service_name; /* Controlled identifier, required. */
    const char *ca_file;      /* Optional PEM trust bundle for HTTPS. */
    const char *bearer_token; /* Optional HTTPS-only bearer credential. */
    unsigned timeout_ms;      /* Defaults to 2000, maximum 5000. */
    unsigned sample_basis_points;
    size_t capacity;
} bare_otlp_options;

/* Optional NETWORK=1 OTLP/HTTP JSON exporter. Requires the host's existing
 * curl lifetime. The options and their strings stay valid through close. */
bare_status bare_otlp_open(const bare_otlp_options *, bare_tracer **);

#endif
