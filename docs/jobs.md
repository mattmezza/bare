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

## Run workers in the server process

An app that serves HTTP and runs jobs in one process can let bare own its background threads. List a handler for each job kind and any periodic tasks, then start the workers next to the server.

```c
static bare_status send_receipt(void *context, const bare_job *job, const bare_worker_control *control)
{
    (void)control;
    return receipt_deliver(context, (bare_str){job->payload, job->payload_size});
}

static void tick_schedules(void *context, const bare_worker_control *control)
{
    (void)control;
    app_state *app = context;
    bare_schedule_tick(app->db, app->schedules, app->schedule_count, time(NULL), NULL);
}

const bare_job_handler handlers[] = {{"send_receipt", send_receipt}};
const bare_worker_task tasks[] = {{"schedules", 10000, tick_schedules}};
bare_workers *workers;
bare_status status = bare_workers_start(&(bare_workers_options){
    .context = app, .db = app->db,
    .handlers = handlers, .handler_count = 1, .job_threads = 2, .lease_seconds = 120,
    .tasks = tasks, .task_count = 1,
}, &workers);
```

Each job thread claims a due job, runs the handler for its kind, and acknowledges it when the handler returns `BARE_OK`. Any other status, or a kind with no handler, fails that attempt and lets the queue retry it with backoff. Each periodic task runs on its own thread. It runs once at start and then again `interval_ms` after each run returns, so a slow webhook task does not hold up scheduled messages. Threads that find no work wait `.poll_ms`, which defaults to one second.

Leases do not renew. Keep each handler well inside `.lease_seconds`, because an expired lease delivers the job again. Write every handler so that a second delivery is harmless.

On shutdown, stop the workers before the server:

```c
while (bare_workers_stop(workers, 5000) == BARE_DEADLINE) {}
while (bare_server_stop(server, 5000) == BARE_DEADLINE) {}
bare_server_destroy(server);
```

Stop wakes idle threads immediately. A running handler or task finishes its current call, and nothing cancels a thread. A long task can check `bare_workers_stopping(control)` between units of work and return early. A handler that stops early should return a non-OK status so the job runs again later. A successful stop joins every thread and frees the handle. `BARE_DEADLINE` leaves it running down, so you can call stop again. Block `SIGTERM` and `SIGINT` before starting workers so the threads inherit the mask. [Worker API](../include/bare_jobs.h)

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

Call this from your worker on a regular poll, or from a [periodic task](#run-workers-in-the-server-process). The first tick registers the next matching slot, including the current second if it matches. After downtime, the scheduler queues the newest due slot and counts older missed slots. The ledger update and job insert commit together. Use a new name for a cadence change and retire the previous declaration on all workers. [Scheduler API](../include/bare_jobs.h) · [Run nightly retention](team-operations.md#enable-nightly-retention)

### Keep one occurrence active

`BARE_SCHEDULE_COALESCE` skips due slots while the previous occurrence is queued, leased or waiting to retry. The scheduler counts those under **Overlap skips** and resumes on the next regular slot after the previous job finishes or fails permanently. By default, distinct occurrences can queue independently.

Apply the schedule overlap migration before enabling this mode. When changing an existing schedule, pause its schedulers and drain jobs queued under the old policy before restarting. An operator retry can return a conflict while another occurrence is active. Redelivery of the same job after lease expiry still follows the at-least-once contract. [Migration](../starters/team/migrations/0018_schedule_overlap.sql) · [Concurrent scheduler fixture](../tools/operations_smoke.py)

## Deliver signed webhooks from the outbox

Use the outbox when a committed change should notify a URL, such as an integration that a workspace admin set up. Each delivery belongs to a subscription, your app's name for one integration. bare stores the event in a delivery table, signs it with the subscription's current secret when the worker sends it and records whether it arrived.

Copy the delivery table from the team starter into your app's migrations. Keep the column names and checks, because bare reads and updates them. [Migration](../starters/team/migrations/0019_webhook_deliveries.sql) · [Webhook API](../include/bare_webhook.h)

### Enqueue an event for a subscription

Call `bare_webhook_enqueue()` in the same write transaction as the business change. Name the subscription and, optionally, the record the event describes:

```c
char subscription[32], reference[32];
snprintf(subscription, sizeof(subscription), "integration:%lld", integration_id);
snprintf(reference, sizeof(reference), "message:%lld", message_id);
return bare_webhook_enqueue(tx, &(bare_webhook_event){
    .subscription = {subscription, strlen(subscription)},
    .reference = {reference, strlen(reference)},
    .topic = BARE_STR("message.created"),
    .json = event_json,
    .available_at = now,
    .max_attempts = 8,
});
```

Propagate a failure so the business write rolls back. After commit, `bare_webhook_deliveries` has a `pending` row with a random 64-character delivery ID, and the job queue has a `bare_webhook_delivery` job that carries only that ID.

### Deliver from a worker

Write a resolver that looks up the subscription's endpoint, secret and signer. The worker calls it each time it sends, inside a read transaction, so an edited URL or rotated secret applies to deliveries that are already queued. Return `BARE_NOT_FOUND` for a deleted or disabled integration.

```c
static bare_status resolve_integration(void *app, bare_tx *tx, bare_str subscription,
                                       bare_webhook_target *target)
{
    integration found = {0};
    bare_status status = integration_by_subscription(tx, subscription, &found);
    if (status != BARE_OK) return status; /* BARE_NOT_FOUND when deleted or disabled. */
    snprintf(target->url, sizeof(target->url), "%s", found.endpoint);
    snprintf(target->secret, sizeof(target->secret), "%s", found.secret);
    target->signer = found.slack ? (bare_webhook_signer){.sign = bare_webhook_sign_slack}
                                 : (bare_webhook_signer){&app_hmac, bare_webhook_sign_hmac};
    return BARE_OK;
}

static bare_status deliver_webhook(void *context, const bare_job *job, const bare_worker_control *control)
{
    (void)control;
    app_state *app = context;
    return bare_webhook_deliver(&app->outbox, job, bare_clock_system(NULL));
}
```

At startup, fill the outbox once and register the handler for `BARE_WEBHOOK_DELIVERY_JOB`:

```c
static const bare_webhook_fetch_options fetch = {.any_port = true};
app->outbox = (bare_webhook_outbox){.db = app->db, .context = app, .resolve = resolve_integration};
bare_status status = bare_webhook_public_transport(&fetch, &app->outbox.transport);
const bare_job_handler handlers[] = {{BARE_WEBHOOK_DELIVERY_JOB, deliver_webhook}};
```

The transport posts through [`bare_public_fetch()`](http-client.md#fetch-a-user-supplied-url), so a URL that resolves to a private or loopback address is refused. It requires HTTPS, follows no redirects, reads at most 512 bytes of the reply and gives up after 2 seconds to connect or 10 seconds in total. Build with `NETWORK=1`. Set `.allow_http` and `.allow_private` only in development and tests.

`bare_webhook_deliver()` reads the delivery and resolves its target in one read transaction. It signs and posts outside any transaction, then records the outcome in a short write transaction.

| Outcome | Delivery row | Job |
| --- | --- | --- |
| The endpoint replies 2xx | `delivered`, with `delivered_at` | Acknowledged |
| Another status, a timeout or a refused URL | `pending`, with `attempts` and `last_status` | Retried with backoff |
| The job's last attempt fails | `failed` | Failed |
| The resolver returns `BARE_NOT_FOUND` | `failed` | Acknowledged |
| The row is gone or already delivered | Unchanged | Acknowledged without sending |

A retry or a redelivery after lease expiry sends the same delivery ID. Receivers should store the ID with their side effect and answer 2xx to an ID they have already processed.

### Show and edit deliveries

Count outcomes per subscription for an admin page:

```sql
SELECT count(*) FILTER (WHERE status = 'delivered') AS delivered,
       count(*) FILTER (WHERE status = 'failed') AS failed
FROM bare_webhook_deliveries WHERE subscription = ?1;
```

You can rewrite a delivery's body while it is still pending, for example after the message it describes is edited. The signature is computed from the current body when the worker sends, so the receiver always gets a matching signature. Keep the body a JSON object within the size limit.

```sql
UPDATE bare_webhook_deliveries SET body = json_set(body, '$.event.text', ?2)
WHERE reference = ?1 AND status = 'pending';
```

Deleting a pending row cancels the delivery. The worker then acknowledges its job without sending.

### Choose a signer

A signer adds the signature headers for one request. The resolver picks one per subscription.

| Signer | Headers | Signed bytes |
| --- | --- | --- |
| `bare_webhook_sign_bare` | `Bare-Delivery-Id`, `Bare-Topic`, `Bare-Timestamp`, `Bare-Signature: v1=<hex>` | `timestamp.id.topic.` followed by the body |
| `bare_webhook_sign_slack` | `X-Slack-Signature: v0=<hex>`, `X-Slack-Request-Timestamp` | `v0:timestamp:` followed by the body |
| `bare_webhook_sign_hmac` | Your signature header with `sha256=<hex>`, and optionally a delivery header with the ID | The body |

Each `<hex>` is the lowercase hex HMAC-SHA256 under the subscription's secret. Configure the HMAC signer with your header names:

```c
static const bare_webhook_hmac app_hmac = {
    .signature_header = "X-Chat-Signature",
    .delivery_header = "X-Chat-Delivery",
};
```

For another scheme, write a function with the same signature as the built-ins that computes the value and calls `bare_webhook_header_add()`. A signer can add up to four headers. The outbox adds `Content-Type: application/json`.

### Sign a request outside the outbox

Use `bare_webhook_sign()` when a request is sent and answered right away, such as a Slack-style slash command. It fills headers in your own storage and allocates nothing:

```c
bare_webhook_headers signed_headers;
bare_status status = bare_webhook_sign(&(bare_webhook_signer){.sign = bare_webhook_sign_slack},
    &(bare_webhook_message){.body = form, .secret = secret, .timestamp = now}, &signed_headers);
bare_header headers[5] = {{"Content-Type", "application/x-www-form-urlencoded"}};
memcpy(headers + 1, signed_headers.items, signed_headers.count * sizeof(*headers));
/* Send with bare_public_fetch(), .headers = headers, .header_count = signed_headers.count + 1. */
```

To check an incoming signature, sign the received body with the same signer and timestamp, then compare the header values with `bare_webhook_signature_equal()`, which runs in constant time. Reject timestamps outside a few minutes of your clock.

### Limits and retention

| Field | Limit |
| --- | --- |
| Body | A JSON object of up to 65,536 bytes (`BARE_WEBHOOK_MAX_BODY`) |
| Topic | Up to 64 bytes of `a-z`, `0-9`, `.`, `_` and `-` |
| Subscription and reference | Up to 64 bytes of letters, digits, `.`, `_`, `:`, `/` and `-` |
| Secret | 1–256 bytes of text |
| URL | An absolute `https://` URL of up to 2,048 bytes |

Rows stay in the table until your app deletes them. Prune finished deliveries from a [recurring job](#run-a-recurring-job):

```sql
DELETE FROM bare_webhook_deliveries WHERE status <> 'pending' AND created_at < ?1;
```

`created_at` is SQLite's clock at enqueue and `delivered_at` is the worker's `now`, both in UTC epoch seconds. If a worker dies during a job's last attempt, the queue marks the job failed when its lease expires and the row stays `pending`. Find those through failed `bare_webhook_delivery` jobs in `bare_jobs`. [Delivery tests](../tests/drivers.c)

### Send to the operator's endpoint

Leave `.subscription` empty to send every event to one endpoint that the operator configures, as the team starter does. The JSON object is then at most 3,900 bytes and the queued `bare_webhook` job is itself the outbox record. Deliver it with `bare_webhook_send()` and the `bare_curl_webhook()` driver. [Configure a destination](team-operations.md#configure-the-webhook-destination)

The receiver gets `Bare-Delivery-Id`, `Bare-Topic`, `Bare-Timestamp`, and `Bare-Signature`. Verify the signature as `v1=` plus lowercase hex HMAC-SHA256 of `timestamp.id.topic.` followed by the exact request body. Compare signatures in constant time, allow a short clock skew, and record the stable delivery ID atomically with the receiver's side effect. Acknowledge a previously processed ID with a 2xx so the worker can finish. [HTTPS fixture](../tools/tls_smoke.py)
