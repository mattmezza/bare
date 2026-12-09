#include "bare_metrics.h"
#include "bare_jobs.h"
#include "internal.h"
#include "metrics.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>

static const unsigned boundaries_ms[BARE_LATENCY_BUCKETS] = {1, 2, 5, 10, 25, 50, 100, 250, 500, 1000, 2500, 5000};
static const char *const stages[BARE_HTTP_STAGES] = {"total", "receive", "queue", "handler", "send"};

void bare_latency_observe(bare_http_latency *metrics, const uint64_t durations[BARE_HTTP_STAGES])
{
    for (size_t i = 0; i < BARE_HTTP_STAGES; ++i) {
        bare_latency *stage = &metrics->stages[i];
        uint64_t ms = durations[i];
        size_t bucket = 0;
        while (bucket < BARE_LATENCY_BUCKETS && ms > boundaries_ms[bucket]) ++bucket;
        ++stage->bins[bucket];
        stage->sum_ms += ms;
    }
}

/* Leave room for twenty-digit counters across the full set of series. */
typedef struct { char data[12 * 1024]; size_t len; bool failed; } exposition;

static void append(exposition *out, const char *format, ...) __attribute__((format(printf, 2, 3)));

static void append(exposition *out, const char *format, ...)
{
    if (out->failed) return;
    va_list args;
    va_start(args, format);
    size_t remaining = sizeof(out->data) - out->len;
    int written = vsnprintf(out->data + out->len, remaining, format, args);
    va_end(args);
    if (written < 0 || (size_t)written >= remaining) out->failed = true;
    else out->len += (size_t)written;
}

static void metric(exposition *out, const char *name, const char *type, const char *help, uint64_t value)
{
    append(out, "# HELP %s %s\n# TYPE %s %s\n%s %" PRIu64 "\n", name, help, name, type, name, value);
}

static void histogram(exposition *out, const bare_http_latency *latency)
{
    append(out, "# HELP bare_http_duration_seconds Time spent in each stage of completed ordinary HTTP responses.\n"
                "# TYPE bare_http_duration_seconds histogram\n");
    for (size_t i = 0; i < BARE_HTTP_STAGES; ++i) {
        const bare_latency *stage = &latency->stages[i];
        uint64_t count = 0;
        for (size_t bucket = 0; bucket < BARE_LATENCY_BUCKETS; ++bucket) {
            unsigned bound = boundaries_ms[bucket];
            count += stage->bins[bucket];
            append(out, "bare_http_duration_seconds_bucket{stage=\"%s\",le=\"%u.%03u\"} %" PRIu64 "\n",
                   stages[i], bound / 1000, bound % 1000, count);
        }
        count += stage->bins[BARE_LATENCY_BUCKETS];
        append(out, "bare_http_duration_seconds_bucket{stage=\"%s\",le=\"+Inf\"} %" PRIu64 "\n"
                    "bare_http_duration_seconds_sum{stage=\"%s\"} %" PRIu64 ".%03" PRIu64 "\n"
                    "bare_http_duration_seconds_count{stage=\"%s\"} %" PRIu64 "\n",
               stages[i], count, stages[i], stage->sum_ms / 1000, stage->sum_ms % 1000, stages[i], count);
    }
}

static void responses(exposition *out, const bare_http_latency *latency)
{
    append(out, "# HELP bare_http_responses_total Responses to admitted requests by status class.\n"
                "# TYPE bare_http_responses_total counter\n");
    for (unsigned i = 0; i < 5; ++i) {
        append(out, "bare_http_responses_total{status_class=\"%uxx\"} %" PRIu64 "\n", i + 1, latency->responses[i]);
    }
}

bare_response *bare_prometheus(bare_request *request, const bare_prometheus_options *options)
{
    if (!request) return NULL;
    request->metrics_scrape = true;
    const bare_prometheus_options config = options ? *options : (bare_prometheus_options){0};
    if (config.jobs && !config.database) return bare_error(request, BARE_INVALID);
    bare_metrics http = bare_request_metrics(request);
    exposition out = {0};
    metric(&out, "bare_requests_admitted_total", "counter", "Requests admitted by the server.", http.admitted);
    metric(&out, "bare_requests_rejected_total", "counter", "Requests rejected by runtime limits.", http.rejected);
    metric(&out, "bare_requests_completed_total", "counter", "Admitted requests released by the server.", http.completed);
    metric(&out, "bare_requests_cancelled_total", "counter", "Admitted requests cancelled by the server.", http.cancelled);
    metric(&out, "bare_connections_rejected_total", "counter", "Connections refused by the server.", http.connection_rejects);
    metric(&out, "bare_websocket_published_total", "counter", "Messages accepted by bare_server_publish.", http.published);
    metric(&out, "bare_websocket_publish_rejected_total", "counter", "Publishes refused by a full queue.", http.publish_rejects);
    metric(&out, "bare_requests_queued", "gauge", "Requests waiting for a worker.", http.queued);
    metric(&out, "bare_requests_active", "gauge", "Requests running on workers.", http.active);
    metric(&out, "bare_streams_active", "gauge", "Active streaming responses.", http.streams);
    metric(&out, "bare_websockets_active", "gauge", "Active WebSocket connections.", http.websockets);
    metric(&out, "bare_connections_active", "gauge", "Active connections.", http.connections);

    bare_http_latency latency;
    if (bare_http_latency_snapshot(request, &latency)) {
        responses(&out, &latency);
        histogram(&out, &latency);
    }
    if (config.rate_limit)
        metric(&out, "bare_rate_limit_rejections_total", "counter", "Rate-limit decisions with a retry interval.",
               bare_rate_rejections(config.rate_limit));
    if (config.database) {
        bare_db_contention busy = bare_db_contention_stats(config.database);
        append(&out, "# HELP bare_db_busy_total Database operations that returned busy.\n"
                     "# TYPE bare_db_busy_total counter\n"
                     "bare_db_busy_total{source=\"pool\"} %" PRIu64 "\n"
                     "bare_db_busy_total{source=\"sqlite\"} %" PRIu64 "\n", busy.pool, busy.sqlite);
    }
    if (config.jobs) {
        bare_job_metrics jobs;
        bool up = bare_jobs_metrics(config.database, request, &jobs) == BARE_OK;
        metric(&out, "bare_job_metrics_up", "gauge", "Whether the shared job counters could be read.", up);
        if (up) {
            metric(&out, "bare_job_retries_total", "counter", "Committed redeliveries in this job database.", jobs.retried);
            metric(&out, "bare_job_failures_total", "counter", "Committed terminal failures in this job database.", jobs.failed);
        }
    }
    bare_trace_metrics traces = bare_tracer_metrics(config.tracer);
    metric(&out, "bare_trace_spans_exported_total", "counter", "Spans accepted by the trace sink.", traces.exported);
    metric(&out, "bare_trace_spans_dropped_total", "counter", "Spans dropped before export.", traces.dropped);
    metric(&out, "bare_trace_spans_failed_total", "counter", "Spans rejected by the trace sink.", traces.failed);
    const bare_logger *logger = config.logger ? config.logger : bare_request_logger(request);
    bare_log_metrics logs = bare_logger_metrics(logger);
    metric(&out, "bare_log_records_written_total", "counter", "Log records accepted by the server log sink.", logs.written);
    metric(&out, "bare_log_records_dropped_total", "counter", "Log records dropped before reaching the server log sink.", logs.dropped);
    metric(&out, "bare_log_records_failed_total", "counter", "Log records rejected by the server log sink.", logs.failed);

    if (out.failed) return bare_error(request, BARE_INTERNAL);
    return bare_reply(request, 200, "text/plain; version=0.0.4; charset=utf-8", (bare_str){out.data, out.len});
}
