---
description: Enqueue SQLite jobs, inspect delivery and retries, run recurring work, and send signed webhooks.
---

# Jobs and scheduling

Queue work such as sending a receipt or building a report, then let a worker handle it after the HTTP request. Enqueue in the same SQLite transaction as the business change so the job becomes visible only after commit.

## Enqueue in the commit

Call `bare_job_enqueue()` inside a write transaction after the business write succeeds. For a receipt, pass the order ID as a short payload and the locale selected for the message.

```c
return bare_job_enqueue(tx, &(bare_job_input){
    .kind = BARE_STR("send_receipt"),
    .payload = order_id,
    .locale = locale,
    .available_at = now,
    .max_attempts = 5,
});
```

Here `now` is the current UTC epoch second. Set a future `.available_at` to delay delivery. The queue copies the `bare_str` fields during the call. Keep the payload within 4,096 bytes, usually just enough to identify the work. Propagate an enqueue failure so the business write rolls back. A standalone app can run `./app worker` under a supervisor. A custom worker uses the claim and acknowledgement API. [Queue API](../include/bare_jobs.h)

<div id="run-a-job-locally" aria-hidden="true"></div>

[Run one delivery in the worked application](team-operations.md#run-a-job-locally)

## Handle retries

| When | What happens |
| --- | --- |
| A worker claims a ready job with `bare_job_claim()` | SQLite records a lease and an attempt number. |
| Work succeeds | Call `bare_job_ack()` to mark that attempt done. |
| Work fails | Call `bare_job_fail()` to retry with backoff or mark it failed at the attempt limit. |
| A worker exits before acknowledging | An expired lease lets another worker claim an eligible job. |

Delivery is at least once. A crash after sending a receipt can cause the same job to run again. Use its stable ID as an idempotency key when the destination supports one. Keep I/O outside the write transaction. Pass current time to acknowledgement and failure so the queue can reject a stale attempt. [Queue API](../include/bare_jobs.h) · [Inspect failures](operations.md#read-request-timings)

## Run a recurring job

Declare a stable schedule name, a UTC cadence and the job it should enqueue. This example queues a daily cleanup at 03:00 UTC.

```c
const bare_schedule_spec cleanup = {
    .name = BARE_STR("daily_cleanup"),
    .every_seconds = 86400,
    .offset_seconds = 3 * 3600,
    .job = {.kind = BARE_STR("cleanup"), .locale = BARE_STR("en"), .max_attempts = 3},
    .overlap = BARE_SCHEDULE_COALESCE,
};

bare_status status = bare_schedule_tick(db, &cleanup, 1, now, NULL);
```

Call this from your worker on a regular poll. The first tick registers the next matching slot, including the current second if it matches. After downtime, the scheduler queues the newest due slot and counts older missed slots. The ledger update and job insert commit together. Use a new name for a cadence change and retire the previous declaration on all workers. [Scheduler API](../include/bare_jobs.h) · [Run nightly retention](team-operations.md#enable-nightly-retention)

### Keep one occurrence active

`BARE_SCHEDULE_COALESCE` skips due slots while the previous occurrence is queued, leased or waiting to retry. The scheduler counts those under **Overlap skips** and resumes on the next regular slot after the previous job finishes or fails permanently. By default, distinct occurrences can queue independently.

Apply the schedule overlap migration before enabling this mode. When changing an existing schedule, pause its schedulers and drain jobs queued under the old policy before restarting. An operator retry can return a conflict while another occurrence is active. Redelivery of the same job after lease expiry still follows the at-least-once contract. [Migration](../starters/team/migrations/0018_schedule_overlap.sql) · [Concurrent scheduler fixture](../tools/operations_smoke.py)

## Deliver signed webhooks from the outbox

Call `bare_webhook_enqueue()` in the same transaction as the business change. Provide a topic, a JSON object of up to 3,900 bytes, and a retry limit. The queued job is the outbox record. The worker handles HTTPS delivery after commit. [Webhook API](../include/bare_webhook.h) · [Configure a destination](team-operations.md#configure-the-webhook-destination)

The receiver gets `Bare-Delivery-Id`, `Bare-Topic`, `Bare-Timestamp`, and `Bare-Signature`. Verify the signature as `v1=` plus lowercase hex HMAC-SHA256 of `timestamp.id.topic.` followed by the exact request body. Compare signatures in constant time, allow a short clock skew, and record the stable delivery ID atomically with the receiver's side effect. Acknowledge a previously processed ID with a 2xx so the worker can finish. [HTTPS fixture](../tools/tls_smoke.py)
