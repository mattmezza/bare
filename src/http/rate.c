#include "bare_middleware.h"
#include "internal.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct {
    char key[96];
    size_t length;
    uint64_t expires;
    unsigned used;
} rate_entry;

struct bare_rate_limiter {
    pthread_mutex_t mutex;
    bare_rate_options options;
    rate_entry *entries;
    char bucket[65];
    atomic_uint_fast64_t rejected;
};

bare_status bare_rate_open(const bare_rate_options *options, bare_rate_limiter **out)
{
    if (!out) return BARE_INVALID;
    *out = NULL;
    if (!options || !options->requests || !options->window_ms ||
        !options->capacity || options->capacity > 4096 ||
        (options->shared && (!options->bucket || !*options->bucket ||
         strnlen(options->bucket, 65) == 65 ||
         strspn(options->bucket, "abcdefghijklmnopqrstuvwxyz0123456789-") != strlen(options->bucket))))
        return BARE_INVALID;
    bare_rate_limiter *limit = calloc(1, sizeof(*limit));
    if (!limit) return BARE_INTERNAL;
    if (options->shared) {
        memcpy(limit->bucket, options->bucket, strlen(options->bucket) + 1);
    } else {
        limit->entries = calloc(options->capacity, sizeof(*limit->entries));
    }
    if ((!options->shared && !limit->entries) || pthread_mutex_init(&limit->mutex, NULL)) {
        free(limit->entries);
        free(limit);
        return BARE_INTERNAL;
    }
    limit->options = *options;
    atomic_init(&limit->rejected, 0);
    *out = limit;
    return BARE_OK;
}

uint64_t bare_rate_rejections(const bare_rate_limiter *limit)
{
    return limit ? atomic_load_explicit(&limit->rejected, memory_order_relaxed) : 0;
}

void bare_rate_close(bare_rate_limiter *limit)
{
    if (!limit) return;
    pthread_mutex_destroy(&limit->mutex);
    free(limit->entries);
    free(limit);
}

static unsigned rate_retry_ms(bare_rate_limiter *limit, bare_str key, uint64_t now)
{
    rate_entry *available = NULL;
    unsigned retry = limit->options.window_ms;
    pthread_mutex_lock(&limit->mutex);
    for (size_t i = 0; i < limit->options.capacity; ++i) {
        rate_entry *entry = &limit->entries[i];
        if (entry->expires <= now) {
            if (!available) available = entry;
        } else if (entry->length == key.len && !memcmp(entry->key, key.data, key.len)) {
            if (entry->used < limit->options.requests) {
                ++entry->used;
                retry = 0;
            } else {
                retry = (unsigned)(entry->expires - now);
            }
            available = NULL;
            break;
        }
    }
    if (available) {
        memcpy(available->key, key.data, key.len);
        available->length = key.len;
        available->expires = now + limit->options.window_ms;
        available->used = 1;
        retry = 0;
    }
    pthread_mutex_unlock(&limit->mutex);
    return retry;
}

typedef struct {
    const bare_rate_limiter *limit;
    bare_str key;
    int64_t now, expires, used;
    unsigned retry;
} shared_rate;

static bare_status read_rate(const bare_row *row, void *context)
{
    shared_rate *rate = context;
    rate->expires = bare_row_get(row, 0).i64;
    rate->used = bare_row_get(row, 1).i64;
    return BARE_OK;
}

static bare_status take_shared(bare_tx *tx, void *context)
{
    shared_rate *rate = context;
    const bare_rate_options *options = &rate->limit->options;
    const bare_value keys[] = {bare_text((bare_str){rate->limit->bucket, strlen(rate->limit->bucket)}),
        {.type = BARE_BLOB, .bytes = rate->key}, bare_i64(rate->now)};
    bare_status status = bare_tx_query(tx, "SELECT expires_ms,used FROM bare_rate_windows"
        " WHERE bucket=?1 AND actor_key=?2 AND expires_ms>?3", keys, 3, read_rate, rate);
    if (status != BARE_OK) return status;
    if (rate->expires) {
        if (rate->used >= options->requests) {
            int64_t remaining = rate->expires - rate->now;
            rate->retry = remaining > options->window_ms ? options->window_ms : (unsigned)remaining;
            return BARE_OK;
        }
        return bare_tx_exec(tx, "UPDATE bare_rate_windows SET used=used+1 WHERE bucket=?1 AND actor_key=?2",
                            keys, 2, NULL);
    }
    status = bare_tx_exec(tx, "DELETE FROM bare_rate_windows WHERE bucket=?1 AND expires_ms<=?2",
                          (bare_value[]){keys[0], keys[2]}, 2, NULL);
    if (status != BARE_OK) return status;
    const bare_value values[] = {keys[0], keys[1], bare_i64(rate->now + options->window_ms),
                                  bare_i64((int64_t)options->capacity)};
    int64_t changed = 0;
    status = bare_tx_exec(tx, "INSERT INTO bare_rate_windows(bucket,actor_key,expires_ms,used)"
        " SELECT ?1,?2,?3,1 WHERE (SELECT count(*) FROM bare_rate_windows WHERE bucket=?1)<?4",
        values, 4, &changed);
    if (status == BARE_OK && !changed) rate->retry = options->window_ms;
    return status;
}

bare_status bare_rate_take(bare_rate_limiter *limit, const bare_request *request, bare_str key, unsigned *retry)
{
    if (!retry) return BARE_INVALID;
    *retry = 0;
    if (!limit || !key.data || !key.len || key.len > sizeof(limit->entries[0].key)) return BARE_INVALID;
    if (!limit->options.shared) {
        *retry = rate_retry_ms(limit, key, bare_now_ms());
        if (*retry) atomic_fetch_add_explicit(&limit->rejected, 1, memory_order_relaxed);
        return BARE_OK;
    }
    struct timespec now;
    if (clock_gettime(CLOCK_REALTIME, &now) || now.tv_sec < 0 ||
        (uint64_t)now.tv_sec >= (INT64_MAX - UINT32_MAX) / 1000) return BARE_IO;
    shared_rate rate = {.limit = limit, .key = key, .now = (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000};
    bare_status status = bare_db_write(limit->options.shared, request, take_shared, &rate);
    if (status == BARE_OK) {
        *retry = rate.retry;
        if (*retry) atomic_fetch_add_explicit(&limit->rejected, 1, memory_order_relaxed);
    }
    return status;
}

static bare_response *rate_before(bare_request *request, void *context)
{
    bare_rate_limiter *limit = context;
    if (!limit) return bare_error(request, BARE_INVALID);
    bare_str key = limit->options.key ? limit->options.key(request, limit->options.context)
                                       : bare_request_client_ip(request);
    if (!key.data && !limit->options.key) key = BARE_STR("local");
    if (!key.data && !key.len && limit->options.skip_without_key) return NULL;
    unsigned retry;
    bare_status status = bare_rate_take(limit, request, key, &retry);
    if (status != BARE_OK) return bare_error(request, status);
    if (!retry) return NULL;
    bare_response *response = bare_reply(request, 429, "application/json",
                                         BARE_STR("{\"error\":{\"status\":429}}\n"));
    char seconds[16];
    snprintf(seconds, sizeof(seconds), "%u", retry / 1000 + (retry % 1000 != 0));
    const bare_route *route = bare_request_route(request);
    if (!bare_request_actor(request) && (!route || route->access == BARE_PUBLIC))
        bare_response_header(response, "Cache-Control", "private, no-store");
    return bare_response_header(response, "Retry-After", seconds) == BARE_OK
        ? response : bare_error(request, BARE_INTERNAL);
}

bare_layer bare_rate_limit(bare_rate_limiter *limit)
{
    return (bare_layer){.before = rate_before, .context = limit};
}
