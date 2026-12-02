#ifndef BARE_LOG_H
#define BARE_LOG_H

#include "bare_trace.h"

typedef enum { BARE_LOG_DEBUG, BARE_LOG_INFO, BARE_LOG_WARN, BARE_LOG_ERROR } bare_log_level;
typedef enum { BARE_LOG_SIGNED, BARE_LOG_UNSIGNED, BARE_LOG_BOOLEAN, BARE_LOG_STRING } bare_log_type;

typedef struct {
    const char *name;
    bare_log_type type;
    union { int64_t integer; uint64_t count; bool boolean; bare_str text; } value;
} bare_log_field;

static inline bare_log_field bare_log_int(const char *name, int64_t value)
{
    return (bare_log_field){.name = name, .type = BARE_LOG_SIGNED, .value.integer = value};
}

static inline bare_log_field bare_log_uint(const char *name, uint64_t value)
{
    return (bare_log_field){.name = name, .type = BARE_LOG_UNSIGNED, .value.count = value};
}

static inline bare_log_field bare_log_bool(const char *name, bool value)
{
    return (bare_log_field){.name = name, .type = BARE_LOG_BOOLEAN, .value.boolean = value};
}

static inline bare_log_field bare_log_text(const char *name, bare_str value)
{
    return (bare_log_field){.name = name, .type = BARE_LOG_STRING, .value.text = value};
}

typedef struct {
    const char *name;
    bare_log_level level;
    const bare_log_field *fields;
    size_t field_count;
    uint64_t request_id;      /* Optional. Zero omits it. */
    bare_trace_context trace; /* Optional sampled W3C trace context. */
} bare_log_event;

typedef struct {
    uint64_t unix_ns;
    const char *service_name;
    bare_log_event event;
} bare_log_record;

/* One dedicated thread calls the sink. All views are borrowed through the
 * callback only. Report failures as a non-OK status. Bound callback time. */
typedef bare_status (*bare_log_sink)(void *, const bare_log_record *);
typedef struct {
    const char *service_name; /* Copied at open. ASCII identifier, max 96 bytes. Defaults to "bare". */
    bare_log_sink sink;       /* NULL writes JSON lines up to 4096 bytes to stderr. */
    void *context;           /* Borrowed until close succeeds. */
    unsigned capacity;       /* Defaults to 32 queued records, max 128. */
    bare_log_level minimum;  /* Defaults to DEBUG. */
} bare_logger_options;

typedef struct { uint64_t written, dropped, failed; } bare_log_metrics;

bare_status bare_logger_open(const bare_logger_options *, bare_logger **);
bare_log_metrics bare_logger_metrics(const bare_logger *);

/* Thread-safe. Copies a record before returning. Names are ASCII identifiers
 * (letters, digits, _, -, .), up to 64 bytes for the event and 48 per key.
 * Supply up to 12 distinct fields, with valid UTF-8 text up to 160 bytes.
 * Reserved keys are timestamp, severity, service_name, event, request_id,
 * trace_id and span_id.
 * Use application-selected fields and omit credentials, bodies and personal
 * data. BARE_BUSY means this event was dropped under saturation. A NULL logger
 * or a level below minimum is a successful no-op. The request form uses the
 * logger from the server options and fills in the request ID and trace. */
bare_status bare_log_write(bare_logger *, const bare_log_event *);
bare_status bare_request_log(const bare_request *, const bare_log_event *);

/* Stop producers first. Closes admission and drains up to wait_ms. A deadline
 * leaves the handle live and the sink may still run. Retry close on the owning
 * thread. Success consumes the handle. NULL is a successful no-op. */
bare_status bare_logger_close(bare_logger *, unsigned wait_ms);

#endif
