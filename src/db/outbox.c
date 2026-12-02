#include "bare_webhook.h"
#include "bare_session.h"

#include <inttypes.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <stdio.h>
#include <string.h>
#include <yyjson.h>

enum { MAX_TOPIC = 64, MAX_JSON = 3900 };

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

bare_status bare_webhook_enqueue(bare_tx *tx, const bare_webhook_event *event)
{
    if (!event || !valid_topic(event->topic) || !event->json.data || !event->json.len ||
        event->json.len > MAX_JSON) return BARE_INVALID;
    yyjson_doc *document = yyjson_read(event->json.data, event->json.len, 0);
    bool object = document && yyjson_is_obj(yyjson_doc_get_root(document));
    yyjson_doc_free(document);
    if (!object) return BARE_BAD_INPUT;
    char id[BARE_SECRET_BUFFER];
    bare_status status = bare_secret_generate(id);
    if (status != BARE_OK) return status;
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
    char content[24 + BARE_SECRET_LENGTH + MAX_TOPIC + MAX_JSON];
    int prefix = snprintf(content, sizeof(content), "%" PRId64 ".%.*s.%.*s.", timestamp,
                          (int)delivery.id.len, delivery.id.data, (int)delivery.topic.len,
                          delivery.topic.data);
    if (prefix <= 0 || (size_t)prefix > sizeof(content) - delivery.body.len) return BARE_INTERNAL;
    memcpy(content + prefix, delivery.body.data, delivery.body.len);
    unsigned char mac[32];
    size_t size;
    if (!EVP_Q_mac(NULL, "HMAC", NULL, "SHA256", NULL, signing_key.data, signing_key.len,
                   (const unsigned char *)content, (size_t)prefix + delivery.body.len,
                   mac, sizeof(mac), &size) || size != sizeof(mac)) return BARE_INTERNAL;
    char signature[65];
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(mac); ++i) {
        signature[i * 2] = digits[mac[i] >> 4];
        signature[i * 2 + 1] = digits[mac[i] & 15];
    }
    OPENSSL_cleanse(mac, sizeof(mac));
    signature[64] = 0;
    delivery.signature = (bare_str){signature, 64};
    return driver->send(driver->context, &delivery);
}
