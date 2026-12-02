---
description: Export sampled HTTP request and SQLite job traces to an OpenTelemetry Collector.
---

# Trace export

Use traces to follow a request from its registered route through a job worker. An HTTP span records the response status and time spent receiving, queued, handling and sending. A linked worker span measures a delivery attempt. The team starter propagates request context when it queues an issue change or an invitation. The worker can also sample its own root spans.

Build the network profile and apply migrations. Run the OpenTelemetry Collector with an OTLP HTTP receiver on loopback, or use a verified HTTPS collector endpoint. Set the same options on the web process and workers. The included [collector configuration](../config/otel-collector.yml) prints received spans for local inspection. Run `otelcol --config=config/otel-collector.yml` from the framework checkout to try it.

```sh
bare build --network
export BARE_OTEL_TRACES_ENDPOINT=http://127.0.0.1:4318/v1/traces
export BARE_OTEL_SERVICE_NAME=issues
export BARE_OTEL_SAMPLE=1000
./build/app migrate apply
./build/app serve
# In a second terminal with the same settings
./build/app worker
```

The sample setting uses basis points, so 1,000 means 10% of roots. Set `BARE_OTEL_CA` for a private collector CA and `BARE_OTEL_BEARER_TOKEN` for an HTTPS collector credential. Trust incoming W3C `traceparent` only with `BARE_TRUST_TRACEPARENT=1` behind an edge that owns or sanitizes the header. The default creates independent local traces. The starter exports method, route pattern and status, plus stage timings, trace IDs and the static job operation. Concrete URLs, identities, query values and payloads stay out of spans.

Each server or worker process uses one dedicated thread and up to 128 queued spans. Requests and jobs keep running if the collector is down. The protected metrics endpoint reports exported, dropped and failed spans for the server process. Export is best effort with a bounded shutdown flush. HTTP and job logs carry sampled trace and span IDs. Enable the combined Collector profile to ingest the logs and scrape Prometheus metrics alongside traces. [Combined Collector setup](observability.md#send-all-three-signals-through-the-collector)

Embedders can provide a `bare_tracer_options.export` callback or open an OTLP exporter with `bare_otlp_open()`. Keep the tracer alive until its server stops. Supply `.parent = bare_request_trace(request)` when enqueueing a linked job inside an existing transaction, then start a new consumer span using the loaded job context on each delivery. [Public API](../include/bare_trace.h) · [Collector fixture](../tools/trace_smoke.py) · [OTLP specification](https://opentelemetry.io/docs/specs/otlp/)
