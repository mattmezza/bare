#ifndef BARE_WEBHOOK_H
#define BARE_WEBHOOK_H

#include "bare_drivers.h"

#define BARE_WEBHOOK_JOB "bare_webhook"
#define BARE_WEBHOOK_DELIVERY_JOB "bare_webhook_delivery"
#define BARE_WEBHOOK_MAX_BODY 65536

/* Enqueue in the caller's business write transaction. The JSON object is
 * copied and gets a random 64-character hex delivery ID that retries reuse.
 * Topic is up to 64 bytes of [a-z0-9._-].
 *
 * With a subscription, the event becomes a pending row in
 * bare_webhook_deliveries (copy the team starter's migration 0019) and a
 * BARE_WEBHOOK_DELIVERY_JOB job that carries only the delivery ID. The JSON
 * object can be up to BARE_WEBHOOK_MAX_BODY bytes. Subscription and the
 * optional reference are app-defined identifiers of up to 64 bytes of
 * [A-Za-z0-9._:/-], such as "integration:42" and "message:991". Deliver it
 * with bare_webhook_deliver.
 *
 * Without a subscription, the job itself is the outbox record: the JSON object
 * is at most 3900 bytes, the kind is BARE_WEBHOOK_JOB and bare_webhook_send
 * delivers it to the operator endpoint. */
typedef struct {
    bare_str topic, json;
    int64_t available_at;
    unsigned max_attempts;
    bare_str subscription, reference;
} bare_webhook_event;
bare_status bare_webhook_enqueue(bare_tx *, const bare_webhook_event *);

/* What a signer covers. Views are borrowed for the call. Timestamp is UTC
 * epoch seconds. ID and topic may be empty when the signer does not send
 * them, otherwise each is up to 64 bytes of [A-Za-z0-9._:-]. Secret is
 * 1–256 bytes. */
typedef struct {
    bare_str id, topic, body, secret;
    int64_t timestamp;
} bare_webhook_message;

/* Up to four request headers in caller storage. Names are borrowed from the
 * signer and values point into storage, so use the struct where it was filled. */
typedef struct {
    bare_header items[4];
    size_t count, used;
    char storage[512];
} bare_webhook_headers;
/* Copy one value into storage. CR, LF and NUL are refused. */
bare_status bare_webhook_header_add(bare_webhook_headers *, const char *name, bare_str value);

/* A signer adds headers for a message with bare_webhook_header_add. It runs
 * on the calling thread, must not block and must be safe for concurrent calls.
 * Context, if any, stays alive while the signer is in use. */
typedef struct {
    const void *context;
    bare_status (*sign)(const void *context, const bare_webhook_message *, bare_webhook_headers *);
} bare_webhook_signer;

/* Bare-Delivery-Id, Bare-Topic, Bare-Timestamp and Bare-Signature: v1= plus
 * hex HMAC-SHA256 of "timestamp.id.topic." followed by the body. Needs ID and topic. */
bare_status bare_webhook_sign_bare(const void *, const bare_webhook_message *, bare_webhook_headers *);
/* Slack v0: X-Slack-Signature: v0= plus hex HMAC-SHA256 of "v0:timestamp:"
 * followed by the body, then X-Slack-Request-Timestamp. */
bare_status bare_webhook_sign_slack(const void *, const bare_webhook_message *, bare_webhook_headers *);
/* Context is a bare_webhook_hmac. Sends sha256= plus hex HMAC-SHA256 of the
 * body in signature_header and, when delivery_header is set, the ID in it. */
typedef struct { const char *signature_header, *delivery_header; } bare_webhook_hmac;
bare_status bare_webhook_sign_hmac(const void *, const bare_webhook_message *, bare_webhook_headers *);

/* Sign any bytes, such as a synchronous request, without the outbox. Clears
 * headers first and leaves them empty on failure. Returns BARE_INVALID for a
 * bad message or signer, or the signer's error. */
bare_status bare_webhook_sign(const bare_webhook_signer *, const bare_webhook_message *, bare_webhook_headers *);
/* Constant-time comparison for checking a received signature. */
bool bare_webhook_signature_equal(bare_str expected, bare_str received);

/* Filled by the app's resolver for one delivery. URL and secret are
 * NUL-terminated text. The signer's context outlives the delivery. */
typedef struct {
    char url[2049];
    char secret[257];
    bare_webhook_signer signer;
} bare_webhook_target;

typedef struct {
    const char *url;
    const bare_header *headers;
    size_t header_count;
    bare_str body;
} bare_webhook_post;

/* Called on the delivering thread outside any transaction. Arguments are
 * borrowed for the call. Return BARE_OK with the HTTP status of a completed
 * reply, whatever it is, or an error when there was no reply. */
typedef struct {
    void *context;
    bare_status (*post)(void *, const bare_webhook_post *, int *http_status);
} bare_webhook_transport;

/* A transport that posts through bare_public_fetch, for URLs that users or
 * workspace admins choose. HTTPS is required unless allow_http is set.
 * Redirects are not followed and at most 512 bytes of the reply are read.
 * Keep timeout_ms well inside the job lease. */
typedef struct {
    const char *ca_file;   /* NULL uses the system CA bundle. */
    unsigned connect_ms;   /* Default 2 s, maximum 10 s. */
    unsigned timeout_ms;   /* Default 10 s, maximum 60 s. */
    bool any_port;         /* Allow ports other than 80 and 443. */
    bool allow_http;       /* Development and tests only. */
    bool allow_private;    /* Tests only: permits loopback and private addresses. */
} bare_webhook_fetch_options;
/* Options, which may be NULL, and their strings stay alive while the
 * transport is used. Without NETWORK=1 every post returns BARE_INVALID. */
bare_status bare_webhook_public_transport(const bare_webhook_fetch_options *, bare_webhook_transport *);

/* Resolve runs inside a read transaction on the delivering thread. Look up
 * the subscription's current URL, secret and signer there, so edits and
 * rotated secrets apply to queued deliveries. Return BARE_NOT_FOUND when the
 * subscription is gone or disabled: the delivery is marked failed and the job
 * is not retried. Any other error retries the job. The outbox and its context
 * stay alive while deliveries run. */
typedef struct {
    bare_db *db;
    void *context;
    bare_status (*resolve)(void *context, bare_tx *, bare_str subscription, bare_webhook_target *);
    bare_webhook_transport transport;
} bare_webhook_outbox;

/* Run from a job handler for BARE_WEBHOOK_DELIVERY_JOB on a worker thread.
 * Reads the delivery and resolves its target in one read transaction, signs
 * the current body with timestamp now (UTC epoch seconds), posts it with
 * Content-Type application/json outside any transaction, then records
 * attempts, last_status and status in a short write transaction. A 2xx marks
 * the row delivered. Any other outcome returns an error so the job retries
 * with backoff, and the row becomes failed once the job has no attempts left.
 * Returns BARE_OK, so the caller acknowledges, after delivery, after
 * BARE_NOT_FOUND from resolve, or when the row is missing or already
 * delivered. A retried or redelivered job sends the same delivery ID. */
bare_status bare_webhook_deliver(const bare_webhook_outbox *, const bare_job *, int64_t now);

/* Operator-endpoint deliveries without a subscription. */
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
