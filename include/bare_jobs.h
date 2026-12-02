#ifndef BARE_JOBS_H
#define BARE_JOBS_H
#include "bare_db.h"

/* Application migrations must create the bare_jobs table using the starter's
 * schema. Time values are UTC epoch seconds from the app's clock. Enqueue
 * copies strings through SQLite in the caller's existing write transaction. */
typedef struct {
    bare_str kind, payload, locale;
    int64_t available_at;
    unsigned max_attempts;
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
bare_status bare_job_claim(bare_db *, int64_t now, unsigned lease_seconds, bare_job *);
bare_status bare_job_ack(bare_db *, int64_t now, const bare_job *);
bare_status bare_job_fail(bare_db *, int64_t now, const bare_job *);
/* Allow one more delivery of a failed job in a caller-owned write tx.
 * The job ID and attempts survive the transition. Returns BARE_CONFLICT
 * if unavailable or the lifetime cap of 30 attempts is exhausted. */
bare_status bare_job_retry(bare_tx *, int64_t id, int64_t now);

typedef int64_t (*bare_clock_now)(void *context);
typedef struct { bare_clock_now now; void *context; } bare_clock;
int64_t bare_clock_system(void *context);
#endif
