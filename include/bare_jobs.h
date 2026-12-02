#ifndef BARE_JOBS_H
#define BARE_JOBS_H
#include "bare_db.h"
#include "bare_trace.h"

/* Application migrations must create the bare_jobs table using the starter's
 * schema. Time values are UTC epoch seconds from the app's clock. Enqueue
 * copies strings through SQLite in the caller's existing write transaction. */
typedef struct {
    bare_str kind, payload, locale;
    int64_t available_at;
    unsigned max_attempts;
    bare_trace_context parent; /* Optional. Uses the application's job trace migration. */
} bare_job_input;

typedef struct {
    int64_t id;
    unsigned attempt;
    char kind[65], payload[4097], locale[17];
    size_t payload_size;
} bare_job;

bare_status bare_job_enqueue(bare_tx *, const bare_job_input *);
/* Claim is atomic. An expired lease permits another delivery. A returned job
 * belongs to the caller. Ack and fail are fenced by attempt and lease expiry. */
/* Load a job's persisted parent on the caller thread. An empty context is
 * a successful result for older or untraced jobs. Call only with tracing enabled. */
bare_status bare_job_trace(bare_db *, const bare_job *, bare_trace_context *);
bare_status bare_job_claim(bare_db *, int64_t now, unsigned lease_seconds, bare_job *);
bare_status bare_job_ack(bare_db *, int64_t now, const bare_job *);
bare_status bare_job_fail(bare_db *, int64_t now, const bare_job *);
/* Allow one more delivery of a failed job in a caller-owned write tx.
 * The job ID and attempts survive the transition. Returns BARE_CONFLICT
 * if unavailable or the lifetime cap of 30 attempts is exhausted. */
bare_status bare_job_retry(bare_tx *, int64_t id, int64_t now);

/* Database-wide committed redeliveries and terminal failure transitions
 * since installing the job metrics migration. Retries include lease recovery
 * and operator retries when claimed. Read on a worker or host thread. */
typedef struct { uint64_t retried, failed; } bare_job_metrics;
bare_status bare_jobs_metrics(bare_db *, const bare_request *, bare_job_metrics *);

typedef enum {
    BARE_SCHEDULE_ALLOW_OVERLAP = 0,
    BARE_SCHEDULE_COALESCE
} bare_schedule_overlap;

typedef struct {
    bare_str name;            /* Stable ASCII identifier, up to 64 bytes. */
    unsigned every_seconds;   /* From 1 second to 366 days. */
    unsigned offset_seconds;  /* UTC epoch offset, smaller than the interval. */
    bare_job_input job;       /* The scheduler sets available_at to the due slot. */
    bare_schedule_overlap overlap;
} bare_schedule_spec;

/* Call from a scheduler or worker with the app's UTC clock. Copies arguments
 * synchronously. Each tick registers up to 64 declarations and enqueues the
 * newest due slot per declaration in one transaction. Earlier missed slots
 * are counted and skipped. A persisted name keeps its original cadence.
 * The starter migration defines the schedule ledger. Safe across processes.
 * COALESCE requires migration 0018. While an occurrence is pending or running,
 * including retry backoff, due slots are skipped and counted. Operator retry
 * of an older failed occurrence returns BARE_CONFLICT if another is active.
 * Drain previously scheduled jobs before enabling it on an existing name.
 * A lease can still expire and redeliver the same occurrence.
 * On success enqueued, if supplied, receives the number of new queue rows. */
bare_status bare_schedule_tick(bare_db *, const bare_schedule_spec *, size_t count,
                               int64_t now, size_t *enqueued);

typedef int64_t (*bare_clock_now)(void *context);
typedef struct { bare_clock_now now; void *context; } bare_clock;
int64_t bare_clock_system(void *context);
#endif
