#include "bare_webhook.h"
#include "bare_http_client.h"
#include "bare_session.h"

#include <inttypes.h>
#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <yyjson.h>

enum { MAX_TOPIC = 64, MAX_JSON = 3900, MAX_NAME = 64, MAX_SECRET = 256 };

#define HEADER_CHARS "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ._:-"
static const char header_chars[] = HEADER_CHARS, name_chars[] = HEADER_CHARS "/";

static bool valid_chars(bare_str text, const char *allowed)
{
    if (!text.data || !text.len) return false;
    for (size_t i = 0; i < text.len; ++i)
        if (!text.data[i] || !strchr(allowed, text.data[i])) return false;
    return true;
}

static bool valid_topic(bare_str topic)
{
    return topic.len <= MAX_TOPIC &&
           valid_chars(topic, "0123456789abcdefghijklmnopqrstuvwxyz-_.");
}

static bool valid_name(bare_str name)
{
    return name.len <= MAX_NAME && valid_chars(name, name_chars);
}

static bool json_object(bare_str json, size_t limit)
{
    if (!json.data || !json.len || json.len > limit) return false;
    yyjson_doc *document = yyjson_read(json.data, json.len, 0);
    bool object = document && yyjson_is_obj(yyjson_doc_get_root(document));
    yyjson_doc_free(document);
    return object;
}

static bare_status enqueue_subscribed(bare_tx *tx, const bare_webhook_event *event, const char *id)
{
    bare_str id_text = {id, BARE_SECRET_LENGTH};
    const bare_value row[] = {bare_text(id_text), bare_text(event->subscription), bare_text(event->topic),
        bare_text(event->json), bare_text(event->reference)};
    bare_status status = bare_tx_exec(tx,
        "INSERT INTO bare_webhook_deliveries(id,subscription,topic,body,reference,created_at)"
        " VALUES(?1,?2,?3,?4,?5,unixepoch())", row, 5, NULL);
    if (status != BARE_OK) return status;
    return bare_job_enqueue(tx, &(bare_job_input){.kind = BARE_STR(BARE_WEBHOOK_DELIVERY_JOB),
        .payload = id_text, .locale = BARE_STR("en"), .available_at = event->available_at,
        .max_attempts = event->max_attempts});
}

bare_status bare_webhook_enqueue(bare_tx *tx, const bare_webhook_event *event)
{
    if (!event || !valid_topic(event->topic)) return BARE_INVALID;
    bool subscribed = event->subscription.len;
    if ((subscribed && !valid_name(event->subscription)) ||
        (event->reference.len && (!subscribed || !valid_name(event->reference))) ||
        !event->json.data || !event->json.len ||
        event->json.len > (subscribed ? BARE_WEBHOOK_MAX_BODY : MAX_JSON)) return BARE_INVALID;
    if (!json_object(event->json, BARE_WEBHOOK_MAX_BODY)) return BARE_BAD_INPUT;
    char id[BARE_SECRET_BUFFER];
    bare_status status = bare_secret_generate(id);
    if (status != BARE_OK) return status;
    if (subscribed) return enqueue_subscribed(tx, event, id);
    char payload[BARE_SECRET_LENGTH + 1 + MAX_TOPIC + 1 + MAX_JSON];
    size_t body_at = BARE_SECRET_LENGTH + 2 + event->topic.len;
    memcpy(payload, id, BARE_SECRET_LENGTH);
    payload[BARE_SECRET_LENGTH] = '\n';
    memcpy(payload + BARE_SECRET_LENGTH + 1, event->topic.data, event->topic.len);
    payload[body_at - 1] = '\n';
    memcpy(payload + body_at, event->json.data, event->json.len);
    return bare_job_enqueue(tx, &(bare_job_input){.kind = BARE_STR(BARE_WEBHOOK_JOB),
        .payload = {payload, body_at + event->json.len}, .locale = BARE_STR("en"),
        .available_at = event->available_at, .max_attempts = event->max_attempts});
}

/* Hex HMAC-SHA256 of the concatenated parts, streamed so bodies need no copy. */
static bool hmac_hex(bare_str key, const bare_str *parts, size_t count, char hex[65])
{
    char digest_name[] = "SHA256";
    OSSL_PARAM params[] = {OSSL_PARAM_construct_utf8_string(OSSL_MAC_PARAM_DIGEST, digest_name, 0),
                           OSSL_PARAM_construct_end()};
    EVP_MAC *mac = EVP_MAC_fetch(NULL, "HMAC", NULL);
    EVP_MAC_CTX *context = mac ? EVP_MAC_CTX_new(mac) : NULL;
    unsigned char digest[32];
    size_t size = 0;
    bool ok = context && EVP_MAC_init(context, (const unsigned char *)key.data, key.len, params);
    for (size_t i = 0; ok && i < count; ++i)
        ok = !parts[i].len || EVP_MAC_update(context, (const unsigned char *)parts[i].data, parts[i].len);
    ok = ok && EVP_MAC_final(context, digest, &size, sizeof(digest)) && size == sizeof(digest);
    EVP_MAC_CTX_free(context);
    EVP_MAC_free(mac);
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; ok && i < sizeof(digest); ++i) {
        hex[i * 2] = digits[digest[i] >> 4];
        hex[i * 2 + 1] = digits[digest[i] & 15];
    }
    hex[ok ? 64 : 0] = 0;
    OPENSSL_cleanse(digest, sizeof(digest));
    return ok;
}

bare_status bare_webhook_header_add(bare_webhook_headers *headers, const char *name, bare_str value)
{
    if (!headers || !name || !*name || headers->count >= sizeof(headers->items) / sizeof(*headers->items) ||
        headers->used > sizeof(headers->storage) || value.len >= sizeof(headers->storage) - headers->used ||
        (value.len && (!value.data || memchr(value.data, 0, value.len) || memchr(value.data, '\r', value.len) ||
                       memchr(value.data, '\n', value.len)))) return BARE_INVALID;
    char *at = headers->storage + headers->used;
    if (value.len) memcpy(at, value.data, value.len);
    at[value.len] = 0;
    headers->used += value.len + 1;
    headers->items[headers->count++] = (bare_header){name, at};
    return BARE_OK;
}

static bare_status add_signature(bare_webhook_headers *headers, const char *name, const char *prefix,
                                 bare_str secret, const bare_str *parts, size_t count)
{
    char value[80];
    size_t length = strlen(prefix);
    memcpy(value, prefix, length);
    if (!hmac_hex(secret, parts, count, value + length)) return BARE_INTERNAL;
    bare_status status = bare_webhook_header_add(headers, name, (bare_str){value, length + 64});
    OPENSSL_cleanse(value, sizeof(value));
    return status;
}

bare_status bare_webhook_sign_bare(const void *context, const bare_webhook_message *message,
                                   bare_webhook_headers *headers)
{
    (void)context;
    if (!message->id.len || !message->topic.len) return BARE_INVALID;
    char timestamp[24];
    bare_str time_text = {timestamp, (size_t)snprintf(timestamp, sizeof(timestamp), "%" PRId64, message->timestamp)};
    const bare_str parts[] = {time_text, BARE_STR("."), message->id, BARE_STR("."), message->topic,
                              BARE_STR("."), message->body};
    bare_status status = bare_webhook_header_add(headers, "Bare-Delivery-Id", message->id);
    if (status == BARE_OK) status = bare_webhook_header_add(headers, "Bare-Topic", message->topic);
    if (status == BARE_OK) status = bare_webhook_header_add(headers, "Bare-Timestamp", time_text);
    return status == BARE_OK ? add_signature(headers, "Bare-Signature", "v1=", message->secret, parts, 7) : status;
}

bare_status bare_webhook_sign_slack(const void *context, const bare_webhook_message *message,
                                    bare_webhook_headers *headers)
{
    (void)context;
    char timestamp[24];
    bare_str time_text = {timestamp, (size_t)snprintf(timestamp, sizeof(timestamp), "%" PRId64, message->timestamp)};
    const bare_str parts[] = {BARE_STR("v0:"), time_text, BARE_STR(":"), message->body};
    bare_status status = add_signature(headers, "X-Slack-Signature", "v0=", message->secret, parts, 4);
    return status == BARE_OK ? bare_webhook_header_add(headers, "X-Slack-Request-Timestamp", time_text) : status;
}

bare_status bare_webhook_sign_hmac(const void *context, const bare_webhook_message *message,
                                   bare_webhook_headers *headers)
{
    const bare_webhook_hmac *options = context;
    if (!options || !options->signature_header || (options->delivery_header && !message->id.len))
        return BARE_INVALID;
    bare_status status = add_signature(headers, options->signature_header, "sha256=", message->secret,
                                       &message->body, 1);
    if (status != BARE_OK || !options->delivery_header) return status;
    return bare_webhook_header_add(headers, options->delivery_header, message->id);
}

bare_status bare_webhook_sign(const bare_webhook_signer *signer, const bare_webhook_message *message,
                              bare_webhook_headers *headers)
{
    if (!headers) return BARE_INVALID;
    *headers = (bare_webhook_headers){0};
    if (!signer || !signer->sign || !message || message->timestamp < 0 || !message->secret.data ||
        !message->secret.len || message->secret.len > MAX_SECRET || (message->body.len && !message->body.data) ||
        (message->id.len && (message->id.len > MAX_NAME || !valid_chars(message->id, header_chars))) ||
        (message->topic.len && (message->topic.len > MAX_NAME || !valid_chars(message->topic, header_chars))))
        return BARE_INVALID;
    bare_status status = signer->sign(signer->context, message, headers);
    if (status != BARE_OK) *headers = (bare_webhook_headers){0};
    return status;
}

bool bare_webhook_signature_equal(bare_str expected, bare_str received)
{
    return expected.len == received.len && expected.len && expected.data && received.data &&
           !CRYPTO_memcmp(expected.data, received.data, expected.len);
}

static bare_status public_post(void *context, const bare_webhook_post *post, int *http_status)
{
    static const bare_webhook_fetch_options defaults = {0};
    const bare_webhook_fetch_options *options = context ? context : &defaults;
    char reply[512];
    bare_public_response response;
    bare_status status = bare_public_fetch(&(bare_public_request){.method = BARE_POST, .url = post->url,
        .require_https = !options->allow_http, .headers = post->headers, .header_count = post->header_count,
        .body = post->body, .buffer = reply, .max_bytes = sizeof(reply), .truncate = true,
        .connect_ms = options->connect_ms, .timeout_ms = options->timeout_ms ? options->timeout_ms : 10000,
        .any_port = options->any_port, .ca_file = options->ca_file, .allow_private = options->allow_private},
        &response);
    *http_status = status == BARE_OK ? response.status : 0;
    return status;
}

bare_status bare_webhook_public_transport(const bare_webhook_fetch_options *options,
                                          bare_webhook_transport *transport)
{
    if (!transport) return BARE_INVALID;
    *transport = (bare_webhook_transport){0};
    if (options && (options->connect_ms > 10000 || options->timeout_ms > 60000)) return BARE_INVALID;
    *transport = (bare_webhook_transport){.context = (void *)options, .post = public_post};
    return BARE_OK;
}

typedef struct {
    const bare_webhook_outbox *outbox;
    bare_str id;
    bool found, delivered;
    char subscription[MAX_NAME + 1], topic[MAX_TOPIC + 1];
    char *body;
    size_t body_size;
    bare_webhook_target target;
    bare_status resolved;
} delivery_load;

static bare_status delivery_row(const bare_row *row, void *context)
{
    delivery_load *load = context;
    bare_str subscription = bare_row_get(row, 0).bytes, topic = bare_row_get(row, 1).bytes;
    bare_str body = bare_row_get(row, 2).bytes, status = bare_row_get(row, 3).bytes;
    if (!valid_name(subscription) || !valid_topic(topic) || body.len > BARE_WEBHOOK_MAX_BODY)
        return BARE_INVALID;
    load->found = true;
    load->delivered = status.len == 9 && !memcmp(status.data, "delivered", 9);
    memcpy(load->subscription, subscription.data, subscription.len);
    memcpy(load->topic, topic.data, topic.len);
    load->body = malloc(body.len + 1);
    if (!load->body) return BARE_INTERNAL;
    if (body.len) memcpy(load->body, body.data, body.len);
    load->body_size = body.len;
    return BARE_OK;
}

static bare_status load_tx(bare_tx *tx, void *context)
{
    delivery_load *load = context;
    const bare_value id = bare_text(load->id);
    bare_status status = bare_tx_query(tx,
        "SELECT subscription,topic,body,status FROM bare_webhook_deliveries WHERE id=?1", &id, 1,
        delivery_row, load);
    if (status != BARE_OK || !load->found || load->delivered) return status;
    load->resolved = load->outbox->resolve(load->outbox->context, tx,
        (bare_str){load->subscription, strlen(load->subscription)}, &load->target);
    return BARE_OK;
}

typedef struct {
    const bare_job *job;
    bare_str id;
    int http_status;
    int64_t now;
    bool delivered, permanent;
} delivery_record;

static bare_status record_tx(bare_tx *tx, void *context)
{
    const delivery_record *record = context;
    const bare_value values[] = {bare_text(record->id), bare_i64(record->job->attempt),
        bare_i64(record->http_status), bare_i64(record->delivered), bare_i64(record->permanent),
        bare_i64(record->job->id), bare_i64(record->now)};
    return bare_tx_exec(tx,
        "UPDATE bare_webhook_deliveries SET attempts=?2,last_status=?3,"
        " status=CASE WHEN ?4 THEN 'delivered' WHEN ?5 OR coalesce((SELECT attempts>=max_attempts"
        " FROM bare_jobs WHERE id=?6),0) THEN 'failed' ELSE 'pending' END,"
        " delivered_at=CASE WHEN ?4 THEN ?7 ELSE delivered_at END"
        " WHERE id=?1 AND status<>'delivered'", values, 7, NULL);
}

static bare_status post_delivery(const bare_webhook_outbox *outbox, const delivery_load *load,
                                 int64_t now, int *http_status)
{
    const bare_webhook_target *target = &load->target;
    bare_webhook_headers signed_headers;
    bare_status status = bare_webhook_sign(&target->signer, &(bare_webhook_message){.id = load->id,
        .topic = {load->topic, strlen(load->topic)}, .body = {load->body, load->body_size},
        .secret = {target->secret, strnlen(target->secret, sizeof(target->secret))}, .timestamp = now},
        &signed_headers);
    if (status != BARE_OK) return status;
    bare_header headers[5] = {{"Content-Type", "application/json"}};
    memcpy(headers + 1, signed_headers.items, signed_headers.count * sizeof(*headers));
    if (!memchr(target->url, 0, sizeof(target->url))) return BARE_INVALID;
    return outbox->transport.post(outbox->transport.context, &(bare_webhook_post){.url = target->url,
        .headers = headers, .header_count = signed_headers.count + 1,
        .body = {load->body, load->body_size}}, http_status);
}

bare_status bare_webhook_deliver(const bare_webhook_outbox *outbox, const bare_job *job, int64_t now)
{
    if (!outbox || !outbox->db || !outbox->resolve || !outbox->transport.post || !job || job->id <= 0 ||
        now < 0 || strcmp(job->kind, BARE_WEBHOOK_DELIVERY_JOB) || job->payload_size != BARE_SECRET_LENGTH)
        return BARE_INVALID;
    delivery_load load = {.outbox = outbox, .id = {job->payload, BARE_SECRET_LENGTH}, .resolved = BARE_INTERNAL};
    if (!valid_chars(load.id, "0123456789abcdef")) return BARE_INVALID;
    bare_status status = bare_db_read(outbox->db, NULL, load_tx, &load);
    delivery_record record = {.job = job, .id = load.id, .now = now};
    if (status == BARE_OK && load.found && !load.delivered) {
        if (load.resolved == BARE_NOT_FOUND) {
            record.permanent = true;
        } else if ((status = load.resolved) == BARE_OK) {
            status = post_delivery(outbox, &load, now, &record.http_status);
            record.delivered = status == BARE_OK && record.http_status >= 200 && record.http_status < 300;
            if (status == BARE_OK && !record.delivered) status = BARE_IO;
        }
        bare_status recorded = bare_db_write(outbox->db, NULL, record_tx, &record);
        if (status == BARE_OK) status = recorded;
    }
    OPENSSL_cleanse(load.target.secret, sizeof(load.target.secret));
    free(load.body);
    return status;
}

static bool delivery_from_job(const bare_job *job, bare_webhook_delivery *delivery)
{
    if (!job || memcmp(job->kind, BARE_WEBHOOK_JOB, sizeof(BARE_WEBHOOK_JOB)) ||
        job->payload_size <= BARE_SECRET_LENGTH + 2 ||
        job->payload_size > sizeof(job->payload) - 1 ||
        job->payload[BARE_SECRET_LENGTH] != '\n') return false;
    delivery->id = (bare_str){job->payload, BARE_SECRET_LENGTH};
    if (!valid_chars(delivery->id, "0123456789abcdef")) return false;
    const char *topic = job->payload + BARE_SECRET_LENGTH + 1;
    const char *end = job->payload + job->payload_size;
    const char *line = memchr(topic, '\n', (size_t)(end - topic));
    if (!line || line + 1 == end) return false;
    delivery->topic = (bare_str){topic, (size_t)(line - topic)};
    delivery->body = (bare_str){line + 1, (size_t)(end - line - 1)};
    return delivery->body.len <= MAX_JSON && valid_topic(delivery->topic);
}

bare_status bare_webhook_send(const bare_webhook_driver *driver, const bare_job *job,
                             bare_str signing_key, int64_t timestamp)
{
    bare_webhook_delivery delivery = {.timestamp = timestamp};
    if (!driver || !driver->send || !signing_key.data || signing_key.len < 32 ||
        signing_key.len > 128 || timestamp < 0 || !delivery_from_job(job, &delivery))
        return BARE_INVALID;
    char time_text[24];
    const bare_str parts[] = {{time_text, (size_t)snprintf(time_text, sizeof(time_text), "%" PRId64, timestamp)},
        BARE_STR("."), delivery.id, BARE_STR("."), delivery.topic, BARE_STR("."), delivery.body};
    char signature[65];
    if (!hmac_hex(signing_key, parts, 7, signature)) return BARE_INTERNAL;
    delivery.signature = (bare_str){signature, 64};
    return driver->send(driver->context, &delivery);
}
