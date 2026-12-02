#ifndef BARE_METRICS_INTERNAL_H
#define BARE_METRICS_INTERNAL_H

#include "bare.h"

enum { BARE_LATENCY_BUCKETS = 12, BARE_HTTP_STAGES = 5 };
typedef struct { uint64_t bins[BARE_LATENCY_BUCKETS + 1], sum_ms; } bare_latency;
typedef struct { bare_latency stages[BARE_HTTP_STAGES]; uint64_t responses[5]; } bare_http_latency;

void bare_latency_observe(bare_http_latency *, const uint64_t durations[BARE_HTTP_STAGES]);
bool bare_http_latency_snapshot(const bare_request *, bare_http_latency *);
bare_logger *bare_request_logger(const bare_request *);

#endif
