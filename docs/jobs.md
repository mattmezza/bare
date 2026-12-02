---
description: Enqueue SQLite jobs, inspect delivery and retries, schedule retention, and send signed webhooks.
---

# Jobs and scheduling

Use a job for work that can finish after your HTTP request, such as email, export generation or webhook delivery. The team starter writes the job to SQLite and runs a separate worker against the same database.

## Run a job locally

Complete an [issue edit](issue-editor.md#send-an-edit) in the quick-start app. From the same project directory, inspect the queue, run one delivery attempt and inspect it again.

```sh
install -d -m 700 mail
./build/app jobs
BARE_MAIL_DIR="$PWD/mail" ./build/app worker --once
./build/app jobs
ls mail
```

Look for an `issue_changed` row with state `done` and a localized `.eml` capture in `mail/`. If more jobs were already waiting, rerun `worker --once` until the issue change runs. In a deployed service, run `./app worker` continuously under a supervisor. To preview or deliver invitations over SMTP, use the [email guide](email.md).

## Enqueue in the commit

Call `bare_job_enqueue()` from the same write transaction that makes the business change. Give it the job kind that your worker recognizes, the data needed to run it, and the time to make it available. This is the shape of the starter's issue-change job, with the issue identifiers packed into `payload`.

```c
return bare_job_enqueue(tx, &(bare_job_input){
    .kind = BARE_STR("issue_changed"),
    .payload = payload,
    .locale = locale,
    .available_at = now,
    .max_attempts = 5,
});
```

Here `now` is the current UTC epoch second. Set a future `available_at` to delay delivery. Use `bare_str` values for `payload` and `locale`. The queue copies the strings inside the call. Keep a job payload within 4,096 bytes and capture the selected locale for a message. Propagate an enqueue failure out of the transaction so the edit and job roll back together. [Issue transaction](../starters/team/issues.c) · [Queue API](../include/bare_jobs.h)

## Handle retries

| When | What happens |
| --- | --- |
| A worker claims a ready job | SQLite gives it a lease and an attempt number. The starter uses a 30-second lease. |
| Work succeeds | The worker acknowledges that attempt and marks the job done. |
| Work fails | The worker schedules a retry with backoff or marks the job failed at its attempt limit. |
| A worker exits before acknowledging | An expired lease lets another worker claim an eligible job. |

Delivery is at least once. A crash after sending an email or webhook can cause the same job to run again. Use its stable ID as an idempotency key where the destination supports one. Keep I/O outside the write transaction. Check delivery state with `./build/app jobs`, or retry a terminal failure through the [operator console](operations.md#read-request-timings). [Worker source](../starters/team/worker.c)

## Run a recurring job

Enable nightly retention at 03:00 UTC and use the same private export directory on all workers. Run from the generated app with migrations applied.

```sh
install -d -m 700 exports
BARE_SCHEDULE_RETENTION=1 BARE_EXPORT_DIR="$PWD/exports" ./build/app worker
```

In another shell in the same app directory, run `./build/app schedule status` to see the cadence, next UTC epoch second, most recent queued slot, missed slots and overlap skips. The operator console's **Schedules** view shows those times in UTC.

To add a schedule, declare a `bare_schedule_spec` with a stable name, fixed interval in seconds, UTC epoch offset and normal job descriptor. Pass it to `bare_schedule_tick()` from the worker. The starter polls every ten seconds. The first tick registers the next matching slot, including the current second if it matches. After downtime it queues the newest due slot and counts earlier skipped slots. The ledger update and job insert commit together, so concurrent workers queue each due slot once. Delivery still follows the normal lease and retry rules. Use a new schedule name for a cadence change and retire the previous declaration on all workers. [Schedule example](../starters/team/schedules.c) · [Scheduler API](../include/bare_jobs.h)

### Keep one occurrence active

Set `.overlap = BARE_SCHEDULE_COALESCE` for jobs such as retention, where another run adds no value while the previous one is still queued, leased or waiting to retry. The scheduler counts those slots under **Overlap skips** and resumes at the next regular slot once the active job finishes or fails permanently. The starter enables this for nightly retention. Schedules that omit `.overlap` allow distinct occurrences to queue independently.

Apply migration `0018_schedule_overlap` before enabling the policy. When enabling it for an existing schedule, pause all schedulers and drain jobs queued under the old policy before restarting them with the new declaration. An operator retry can return a conflict while another occurrence is active. Redelivery of the same job after lease expiry still uses the normal at-least-once contract. [Migration](../starters/team/migrations/0018_schedule_overlap.sql) · [Concurrent scheduler fixture](../tools/operations_smoke.py)

## Deliver signed webhooks from the outbox

Call `bare_webhook_enqueue()` in the same transaction as the business change. Provide a topic, a JSON object of up to 3,900 bytes, and a retry limit. The queued job is the outbox record. When webhook delivery is configured, the team starter queues public issue create, update and delete events with workspace and issue identifiers. [Webhook API](../include/bare_webhook.h)

Build with `NETWORK=1` or use the network release. Configure `BARE_WEBHOOK_URL` and `BARE_WEBHOOK_SECRET` on both the server and worker. Use an operator-controlled HTTPS destination and a random 32–128 byte shared key. Set `BARE_WEBHOOK_CA` for a private CA. Keep the destination configured while the queue drains.

The receiver gets `Bare-Delivery-Id`, `Bare-Topic`, `Bare-Timestamp`, and `Bare-Signature`. Verify the signature as `v1=` plus lowercase hex HMAC-SHA256 of `timestamp.id.topic.` followed by the exact request body. Compare signatures in constant time, allow a short clock skew, and record the stable delivery ID atomically with the receiver's side effect. Acknowledge a previously processed ID with a 2xx so the worker can finish. [HTTPS fixture](../tools/tls_smoke.py)
