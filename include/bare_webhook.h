#ifndef BARE_WEBHOOK_H
#define BARE_WEBHOOK_H

#include "bare_drivers.h"

#define BARE_WEBHOOK_JOB "bare_webhook"

/* The existing job table is the transactional outbox. Enqueue copies an
 * application-serialized JSON object of at most 3900 bytes and gives it a
 * random stable delivery ID. Pass the caller's business write transaction. */
typedef struct {
    bare_str topic, json;
    int64_t available_at;
    unsigned max_attempts;
} bare_webhook_event;
bare_status bare_webhook_enqueue(bare_tx *, const bare_webhook_event *);

typedef struct {
    bare_str id, topic, body, signature;
    int64_t timestamp;
} bare_webhook_delivery;

typedef struct {
    void *context;
    bare_status (*send)(void *, const bare_webhook_delivery *);
} bare_webhook_driver;

/* Called by the standalone job worker on the caller thread after claiming
 * the job. The signing key and delivery views are borrowed for this call.
 * The caller acknowledges only successful delivery. Failed or expired jobs
 * can be delivered again with the same ID. Timestamp is UTC epoch seconds. */
bare_status bare_webhook_send(const bare_webhook_driver *, const bare_job *, bare_str signing_key,
                             int64_t timestamp);
/* Each driver borrows operator-owned endpoint configuration for its lifetime.
 * Use an HTTPS endpoint, a bounded timeout below the job lease, and no credentials
 * in the URL. This adapter exists when libcurl is enabled. */
bare_status bare_curl_webhook(const bare_curl_endpoint *, bare_webhook_driver *);

#endif
