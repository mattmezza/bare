#include "jobs.h"

#include <string.h>
#include <time.h>

static bool bounded(bare_str value, size_t max, bool empty)
{
    return value.len <= max && (empty || value.len) &&
           (!value.len || (value.data && !memchr(value.data, 0, value.len)));
}

bool bare_job_input_valid(const bare_job_input *job)
{
    return job && bounded(job->kind, 64, false) && bounded(job->payload, 4096, true) &&
           bounded(job->locale, 16, false) && job->available_at >= 0 &&
           job->max_attempts && job->max_attempts <= 30;
}

bare_status bare_job_enqueue_scheduled(bare_tx *tx, const bare_job_input *job, bare_str schedule)
{
    if (!bare_job_input_valid(job)) return BARE_INVALID;
    size_t trace_size = strnlen(job->parent.traceparent, sizeof(job->parent.traceparent));
    bare_trace_context parent;
    if (trace_size && (!bare_trace_parse((bare_str){job->parent.traceparent, trace_size}, &parent) ||
                       trace_size != 55)) return BARE_INVALID;
    const bare_value values[] = {bare_text(job->kind), bare_text(job->payload), bare_text(job->locale),
        bare_i64(job->available_at), bare_i64(job->max_attempts), bare_text(schedule)};
    const char *sql = schedule.len ?
        "INSERT INTO bare_jobs(kind,payload,locale,available_at,max_attempts,schedule_name)"
        " VALUES (?1,?2,?3,?4,?5,?6)" :
        "INSERT INTO bare_jobs(kind,payload,locale,available_at,max_attempts) VALUES (?1,?2,?3,?4,?5)";
    bare_status status = bare_tx_exec(tx, sql, values, schedule.len ? 6 : 5, NULL);
    if (status != BARE_OK || !trace_size) return status;
    const bare_value value = bare_text((bare_str){parent.traceparent, trace_size});
    return bare_tx_exec(tx, "INSERT INTO bare_job_traces(job_id,traceparent) VALUES(last_insert_rowid(),?1)",
                        &value, 1, NULL);
}

bare_status bare_job_enqueue(bare_tx *tx, const bare_job_input *job)
{
    return bare_job_enqueue_scheduled(tx, job, (bare_str){0});
}

typedef struct { int64_t id; bare_trace_context *parent; } job_trace;

static bare_status trace_row(const bare_row *row, void *context)
{
    job_trace *trace = context;
    return bare_trace_parse(bare_row_get(row, 0).bytes, trace->parent) ? BARE_OK : BARE_INVALID;
}

static bare_status trace_tx(bare_tx *tx, void *context)
{
    job_trace *trace = context;
    const bare_value id = bare_i64(trace->id);
    return bare_tx_query(tx, "SELECT traceparent FROM bare_job_traces WHERE job_id=?1", &id, 1, trace_row, trace);
}

bare_status bare_job_trace(bare_db *db, const bare_job *job, bare_trace_context *parent)
{
    if (!parent) return BARE_INVALID;
    *parent = (bare_trace_context){0};
    if (!db || !job || job->id <= 0) return BARE_INVALID;
    job_trace trace = {.id = job->id, .parent = parent};
    return bare_db_read(db, NULL, trace_tx, &trace);
}

typedef struct { bare_job *job; int64_t now; unsigned lease; } claim_request;

static bare_status load_job(const bare_row *row, void *argument)
{
    bare_job *job = argument;
    job->id = bare_row_get(row, 0).i64;
    job->attempt = (unsigned)bare_row_get(row, 1).i64;
    bare_str kind = bare_row_get(row, 2).bytes;
    bare_str payload = bare_row_get(row, 3).bytes;
    bare_str locale = bare_row_get(row, 4).bytes;
    if (!bounded(kind, 64, false) || !bounded(payload, 4096, true) ||
        !bounded(locale, 16, false)) return BARE_INVALID;
    memcpy(job->kind, kind.data, kind.len);
    if (payload.len) memcpy(job->payload, payload.data, payload.len);
    memcpy(job->locale, locale.data, locale.len);
    job->payload_size = payload.len;
    return BARE_OK;
}

static bare_status claim_tx(bare_tx *tx, void *argument)
{
    claim_request *claim = argument;
    const bare_value values[] = {bare_i64(claim->now), bare_i64(claim->now + claim->lease)};
    bare_status status = bare_tx_exec(tx,
        "UPDATE bare_jobs SET state='failed', lease_until=0 WHERE state='running' AND lease_until<=?1"
        " AND attempts>=max_attempts", values, 1, NULL);
    if (status != BARE_OK) return status;
    return bare_tx_query(tx,
        "UPDATE bare_jobs SET state='running',attempts=attempts+1,lease_until=?2 WHERE id=("
        " SELECT id FROM bare_jobs WHERE attempts<max_attempts AND "
        " ((state='pending' AND available_at<=?1) OR (state='running' AND lease_until<=?1))"
        " ORDER BY available_at,id LIMIT 1) RETURNING id,attempts,kind,payload,locale",
        values, 2, load_job, claim->job);
}

bare_status bare_job_claim(bare_db *db, int64_t now, unsigned lease_seconds, bare_job *job)
{
    if (!job || now < 0 || !lease_seconds || now > INT64_MAX - lease_seconds) return BARE_INVALID;
    *job = (bare_job){0};
    claim_request claim = {job, now, lease_seconds};
    bare_status status = bare_db_write(db, NULL, claim_tx, &claim);
    if (status != BARE_OK) {
        *job = (bare_job){0};
        return status;
    }
    return job->id ? BARE_OK : BARE_NOT_FOUND;
}

typedef struct { const bare_job *job; int64_t now; bool retry; } completion;

static bare_status finish_tx(bare_tx *tx, void *argument)
{
    completion *completion_data = argument;
    const bare_job *job = completion_data->job;
    unsigned delay = 1U << (job->attempt > 10 ? 10 : job->attempt);
    const bare_value values[] = {bare_i64(job->id), bare_i64(job->attempt),
        bare_i64(completion_data->now), bare_i64(completion_data->now + delay)};
    int64_t changed = 0;
    const char *statement = completion_data->retry ?
        "UPDATE bare_jobs SET state=CASE WHEN attempts>=max_attempts THEN 'failed' ELSE 'pending' END,"
        " lease_until=0,available_at=?4 WHERE id=?1 AND attempts=?2 AND state='running' AND lease_until>?3" :
        "UPDATE bare_jobs SET state='done',lease_until=0"
        " WHERE id=?1 AND attempts=?2 AND state='running' AND lease_until>?3";
    bare_status status = bare_tx_exec(tx, statement, values, completion_data->retry ? 4 : 3, &changed);
    return status == BARE_OK && !changed ? BARE_CONFLICT : status;
}

static bare_status finish(bare_db *db, int64_t now, const bare_job *job, bool retry)
{
    if (!job || job->id <= 0 || !job->attempt || now < 0 || now > INT64_MAX - 1024)
        return BARE_INVALID;
    completion data = {job, now, retry};
    return bare_db_write(db, NULL, finish_tx, &data);
}

bare_status bare_job_ack(bare_db *db, int64_t now, const bare_job *job)
{
    return finish(db, now, job, false);
}

bare_status bare_job_fail(bare_db *db, int64_t now, const bare_job *job)
{
    return finish(db, now, job, true);
}

bare_status bare_job_retry(bare_tx *tx, int64_t id, int64_t now)
{
    if (!tx || id <= 0 || now < 0) return BARE_INVALID;
    const bare_value values[] = {bare_i64(id), bare_i64(now)};
    int64_t changed = 0;
    bare_status status = bare_tx_exec(tx,
        "UPDATE bare_jobs SET state='pending', available_at=?2, lease_until=0, max_attempts=attempts+1"
        " WHERE id=?1 AND state='failed' AND attempts<30", values, 2, &changed);
    return status == BARE_OK && !changed ? BARE_CONFLICT : status;
}

typedef struct { bare_job_metrics value; bool found; } job_metrics_snapshot;

static bare_status job_metrics_row(const bare_row *row, void *context)
{
    job_metrics_snapshot *snapshot = context;
    snapshot->value.retried = (uint64_t)bare_row_get(row, 0).i64;
    snapshot->value.failed = (uint64_t)bare_row_get(row, 1).i64;
    snapshot->found = true;
    return BARE_OK;
}

static bare_status job_metrics_tx(bare_tx *tx, void *context)
{
    return bare_tx_query(tx, "SELECT retried,failed FROM bare_job_metrics WHERE id=1", NULL, 0,
                         job_metrics_row, context);
}

bare_status bare_jobs_metrics(bare_db *db, const bare_request *request, bare_job_metrics *out)
{
    if (!out) return BARE_INVALID;
    *out = (bare_job_metrics){0};
    job_metrics_snapshot snapshot = {0};
    bare_status status = bare_db_read(db, request, job_metrics_tx, &snapshot);
    if (status != BARE_OK) return status;
    if (!snapshot.found) return BARE_NOT_FOUND;
    *out = snapshot.value;
    return BARE_OK;
}

int64_t bare_clock_system(void *context)
{
    (void)context;
    return (int64_t)time(NULL);
}
