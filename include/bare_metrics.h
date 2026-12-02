#ifndef BARE_METRICS_H
#define BARE_METRICS_H

#include "bare_log.h"
#include "bare_middleware.h"

typedef struct {
    bare_db *database;                  /* Optional. Reports contention for this handle. */
    bool jobs;                         /* Read database-wide job counters. Requires the job metrics migration. */
    const bare_rate_limiter *rate_limit; /* Optional. Reports this limiter's decisions. */
    const bare_tracer *tracer;           /* Optional. Reports this exporter's deliveries. */
    const bare_logger *logger;           /* Optional. Defaults to the request's configured logger. */
} bare_prometheus_options;

/* Return a private, request-owned Prometheus response. Register an explicitly
 * authorized operations route. Call on a request worker, as job counters may
 * read SQLite. Options are borrowed for the call. A failed job snapshot sets
 * bare_job_metrics_up to 0 and omits those counters. */
bare_response *bare_prometheus(bare_request *, const bare_prometheus_options *);

#endif
