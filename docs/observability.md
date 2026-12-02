---
description: Scrape Prometheus metrics and correlate HTTP and job logs with traces in OpenTelemetry.
---

# Metrics and structured logs

Use `/metrics` to see whether latency or failures are rising. Use the request log to find a slow operation and the trace to follow it into a job. The team starter exposes metrics with a dedicated bearer credential and emits JSON logs to stderr. It can send sampled traces to an OpenTelemetry Collector when built with `--network`.

## Inspect a running app

Run these commands from the app directory after `bare build`. Configure the same database and service name for `serve` and `worker`.

```sh
umask 077
mkdir -p build/observability
openssl rand -hex 32 > build/observability/metrics.key
export BARE_METRICS_KEY="$(cat build/observability/metrics.key)"
export BARE_OTEL_SERVICE_NAME=bare-team
./build/app migrate apply
./build/app serve 2>build/observability/web.log &
./build/app worker 2>build/observability/worker.log &
curl --fail -H "Authorization: Bearer $BARE_METRICS_KEY" http://127.0.0.1:8080/metrics
jq -c 'select(.event == "http.request.completed" and .slow)' build/observability/web.log
```

Treat the metrics credential as a deployment secret. In production, limit the endpoint to your monitoring network and use HTTPS when the scrape leaves loopback. The Prometheus config in the framework checkout assumes an app on port 8080 and the credentials file shown above. Adjust the target, TLS and credential path for your deployment. [Example Prometheus configuration](../config/prometheus.yml)

## Read the metrics

| Metric | What to check |
| --- | --- |
| `bare_http_duration_seconds` | A histogram for `total`, `receive`, `queue`, `handler` and `send`. `queue` starts when the request enters the worker queue. For spooled bodies, `receive` includes getting the spool ready. |
| `bare_http_responses_total` | Admitted responses grouped into `1xx` through `5xx`. Early admission rejections have their own counters. |
| `bare_requests_queued`, `bare_requests_active`, `bare_requests_rejected_total` | Worker backlog, active handlers and overload rejections. |
| `bare_rate_limit_rejections_total` | A local count of throttled decisions when an actor limiter is configured. |
| `bare_db_busy_total` | `source="pool"` covers connection and in-process write admission. `source="sqlite"` covers busy or locked results during transaction work, including contention with other processes. |
| `bare_job_retries_total`, `bare_job_failures_total` | Persisted redeliveries and terminal failures since migration `0017`. A retry counts when re-claimed. The counters survive worker restarts and cleanup of finished jobs. |
| `bare_job_metrics_up` | Whether the database counters were readable. If it is `0`, job counters are omitted from that scrape. |
| `bare_log_records_*` and `bare_trace_spans_*` | Delivery, drops and sink failures in the web process. |

Successful scrapes and cancelled requests do not contribute latency samples. Streaming responses and WebSockets have their own active gauges. The histogram uses fixed buckets and five stage labels. The same database-wide job counters appear on each web replica that shares the database, so select one scrape target per database for those counters. HTTP, rate and database-contention counts describe the scraped process.

To see whether a slower p95 comes from the worker queue or the handler, graph both stages alongside `total`.

```promql
histogram_quantile(0.95, sum by (le, stage) (rate(bare_http_duration_seconds_bucket[5m])))
```

If queue wait rose above 50 milliseconds, look for requests with that wait and follow a sampled trace from one of them.

```sh
jq -c 'select(.event == "http.request.completed" and .queue_ms >= 50) |
  {timestamp, route, queue_ms, handler_ms, request_id, trace_id}' build/observability/web.log
```

## Send all three signals through the Collector

Use Collector `0.166.0` or a distribution with OTLP HTTP, Prometheus and File Log receivers. Run the included configuration in the framework checkout. Set these variables if the app or its logs live elsewhere. The file receiver tails the web and worker logs and maps their IDs onto OpenTelemetry log records. The Collector scrapes metrics and receives traces on loopback by default. Its debug exporter prints all three signals for local inspection. [Collector configuration](../config/otel-observability.yml) · [OpenTelemetry receivers](https://opentelemetry.io/docs/collector/components/receiver/)

```sh
BARE_METRICS_TOKEN_FILE=/absolute/app/build/observability/metrics.key \
BARE_LOG_FILES='/absolute/app/build/observability/*.log' \
  otelcol --config=config/otel-observability.yml
```

Rebuild the app with `bare build --network`, then start both processes with `BARE_OTEL_TRACES_ENDPOINT=http://127.0.0.1:4318/v1/traces`. Set `BARE_OTEL_SAMPLE=10000` temporarily to see every local trace. Search for the same `trace_id` in the HTTP and worker logs. Each record has its own `span_id`. The `request_id` printed on HTTP records matches the `X-Request-Id` response header. [Trace sampling and TLS configuration](trace-export.md)

For a deployment, configure an exporter for your backend and point the file receiver at your private app logs. The local example reads files from their beginning. Configure persistent file offsets and your platform's log rotation for long-running collection. Prometheus can also scrape bare directly. Metrics and logging work with the default native and static builds. [File Log receiver](https://github.com/open-telemetry/opentelemetry-collector-contrib/tree/v0.166.0/receiver/filelogreceiver)

## Add an application event

Use a stable event name and typed fields. The request helper adds the correlation fields for you.

```c
const bare_log_field fields[] = {bare_log_uint("record_count", count)};
bare_request_log(request, &(bare_log_event){.name = "issues.export.started",
    .level = BARE_LOG_INFO, .fields = fields, .field_count = 1});
```

Outside a request, pass your logger to `bare_log_write()` and supply a trace context when available. An embedder can supply a `bare_log_sink` in `bare_logger_open()` and pass its logger in `bare_server_options`. A sink runs on its own thread. The logger copies submitted fields and drops records under saturation. Stop producers before closing it and keep the sink context alive through successful close. Reuse `bare_prometheus()` from an explicitly authorized GET route and enable `.measure_requests` to collect latency. [Logging API](../include/bare_log.h) · [Metrics API](../include/bare_metrics.h) · [Starter metrics route](../starters/team/routes.c) · [Worker event example](../starters/team/worker.c)

Set `BARE_LOG_LEVEL=warn` for warnings and errors, `debug` to include debug-level app events, or `off` to disable structured logging. `BARE_LOG_REQUESTS=0` disables automatic HTTP completions while keeping app and job events. Built-in events carry timing, status, registered route patterns and job operation names. Keep user input, credential material and payloads out of custom fields. The JSON logger is best effort. Keep transactional security events in the app's audit trail. [Operator audit trail](operations.md#review-the-audit-trail)

From the framework checkout, verify the complete setup against real Prometheus and Collector containers.

```sh
make -C starters/team BUILD="$PWD/build/observe" NETWORK=1
python3 tools/observability_smoke.py build/observe/app
```

See the [observability benchmark](performance.md#observability-overhead) for peak RSS, CPU time, latency and log drops with metrics and request logging enabled.
