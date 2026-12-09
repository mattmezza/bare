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

/* Background workers own their threads. Job threads claim due jobs, run the
 * handler for the job's kind and ack on BARE_OK or fail with backoff on any
 * other status, including an unknown kind. A lease can expire and deliver the
 * same job again, so handlers must be redelivery-safe and should finish well
 * inside lease_seconds. Each periodic task has its own thread: it runs once at
 * start, then again interval_ms after each run returns, so a slow task delays
 * only itself. Run bare_schedule_tick from a task to enqueue recurring jobs.
 * Handlers and tasks run on these threads, which inherit the caller's signal
 * mask. Do not call bare_workers_stop from them. */
typedef struct bare_workers bare_workers;
typedef struct bare_worker_control bare_worker_control;

typedef struct {
    const char *kind; /* Exact job kind. */
    bare_status (*run)(void *context, const bare_job *, const bare_worker_control *);
} bare_job_handler;

typedef struct {
    const char *name;     /* Optional thread name, first 15 bytes. */
    unsigned interval_ms; /* From 1 ms to one day. */
    void (*run)(void *context, const bare_worker_control *);
} bare_worker_task;

typedef struct {
    void *context;                    /* Passed to every handler and task. */
    bare_db *db;                      /* Required with job threads. */
    const bare_job_handler *handlers; /* Up to 64, required with job threads. */
    size_t handler_count;
    unsigned job_threads;             /* Up to 8. */
    unsigned lease_seconds;           /* Default 60, maximum one day. */
    unsigned poll_ms;                 /* Wait after finding no due job. Default 1 s, maximum 60 s. */
    bare_clock clock;                 /* Defaults to the system clock. */
    const bare_worker_task *tasks;    /* Up to 16. */
    size_t task_count;
} bare_workers_options;

/* Start copies options. Arrays, strings, the database and context stay alive
 * until stop succeeds. Returns BARE_INVALID for bad options and
 * BARE_INTERNAL if a thread cannot start, after stopping any it started. */
bare_status bare_workers_start(const bare_workers_options *, bare_workers **);
/* True once stop begins. Long handlers and tasks check it between units of
 * work and return early. A job handler that returns early should return a
 * non-OK status so the job is retried. */
bool bare_workers_stopping(const bare_worker_control *);
/* Call from the host thread that started the workers, usually right before
 * bare_server_stop. Wakes idle threads at once and waits up to wait_ms for
 * running handlers and tasks to return. Threads are never cancelled. Success
 * joins them and frees the handle. BARE_DEADLINE leaves the handle live and
 * stopping, so the host can call stop again. */
bare_status bare_workers_stop(bare_workers *, unsigned wait_ms);
#endif
