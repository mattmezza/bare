#include "bare_cache.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct {
    char *data; /* Key followed by value. */
    size_t key_length, length;
    int64_t expiry;
    uint64_t sequence;
} cache_entry;

struct bare_cache {
    pthread_mutex_t mutex;
    bare_cache_options options;
    cache_entry *entries;
    size_t used;
    uint64_t sequence, revision;
};

static int64_t monotonic_seconds(void *context)
{
    (void)context;
    struct timespec now = {0};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec;
}

bare_status bare_cache_open(const bare_cache_options *options, bare_cache **out)
{
    if (!out) return BARE_INVALID;
    *out = NULL;
    bare_cache_options config = options ? *options : (bare_cache_options){0};
    if (!config.entries) config.entries = 64;
    if (!config.bytes) config.bytes = 64 * 1024;
    if (!config.clock.now) config.clock = (bare_clock){.now = monotonic_seconds};
    if (config.entries > 10000 || config.bytes > 64 * 1024 * 1024) return BARE_INVALID;

    bare_cache *cache = calloc(1, sizeof(*cache));
    if (!cache) return BARE_INTERNAL;
    cache->options = config;
    cache->entries = calloc(config.entries, sizeof(*cache->entries));
    if (!cache->entries || pthread_mutex_init(&cache->mutex, NULL)) {
        free(cache->entries);
        free(cache);
        return BARE_INTERNAL;
    }
    *out = cache;
    return BARE_OK;
}

void bare_cache_close(bare_cache *cache)
{
    if (!cache) return;
    for (size_t i = 0; i < cache->options.entries; ++i) free(cache->entries[i].data);
    free(cache->entries);
    pthread_mutex_destroy(&cache->mutex);
    free(cache);
}

static bool valid_key(bare_str key)
{
    return key.data && key.len && key.len <= 128 && !memchr(key.data, 0, key.len);
}

static int64_t cache_now(bare_cache *cache)
{
    return cache->options.clock.now(cache->options.clock.context);
}

static cache_entry *cache_find(bare_cache *cache, bare_str key)
{
    for (size_t i = 0; i < cache->options.entries; ++i) {
        cache_entry *entry = &cache->entries[i];
        if (key.len == entry->key_length && !memcmp(entry->data, key.data, key.len)) return entry;
    }
    return NULL;
}

static void cache_remove(bare_cache *cache, cache_entry *entry)
{
    cache->used -= entry->length;
    free(entry->data);
    *entry = (cache_entry){0};
}

static cache_entry *cache_live_entry(bare_cache *cache, bare_str key, int64_t now)
{
    cache_entry *entry = cache_find(cache, key);
    if (entry && entry->expiry <= now) {
        cache_remove(cache, entry);
        return NULL;
    }
    return entry;
}

static cache_entry *eviction_candidate(bare_cache *cache, bool allow_free, int64_t now)
{
    cache_entry *oldest = NULL;
    for (size_t i = 0; i < cache->options.entries; ++i) {
        cache_entry *entry = &cache->entries[i];
        if (!entry->data) {
            if (allow_free) return entry;
            continue;
        }
        if (entry->expiry <= now) return entry;
        if (!oldest || entry->sequence < oldest->sequence) oldest = entry;
    }
    return oldest;
}

static bare_status cache_read(bare_cache *cache, bare_str key, int64_t now, bare_cache_buffer *out)
{
    out->len = 0;
    cache_entry *entry = cache_live_entry(cache, key, now);
    if (!entry) return BARE_NOT_FOUND;
    out->len = entry->length;
    if (entry->length > out->capacity) return BARE_TOO_LARGE;
    if (entry->length) memcpy(out->data, entry->data + entry->key_length, entry->length);
    return BARE_OK;
}

/* The limits on key and value lengths bound their sum even on 32-bit hosts. */
static bare_status cache_store(bare_cache *cache, bare_str key, bare_str value, unsigned ttl,
                               int64_t now)
{
    if (value.len > cache->options.bytes) return BARE_TOO_LARGE;
    if (now > INT64_MAX - ttl) return BARE_INVALID;
    char *data = malloc(key.len + value.len);
    if (!data) return BARE_INTERNAL;
    memcpy(data, key.data, key.len);
    if (value.len) memcpy(data + key.len, value.data, value.len);

    cache_entry *entry = cache_find(cache, key);
    if (!entry) entry = eviction_candidate(cache, true, now);
    cache_remove(cache, entry);
    while (value.len > cache->options.bytes - cache->used)
        cache_remove(cache, eviction_candidate(cache, false, now));
    *entry = (cache_entry){.data = data, .key_length = key.len, .length = value.len,
        .expiry = now + ttl, .sequence = ++cache->sequence};
    cache->used += value.len;
    return BARE_OK;
}

bare_status bare_cache_remember(bare_cache *cache, bare_str key, unsigned ttl_seconds,
                                bare_cache_loader load, void *context, bare_cache_buffer *result)
{
    if (result) result->len = 0;
    if (!result || (result->capacity && !result->data) || !valid_key(key) || !ttl_seconds || !load)
        return BARE_INVALID;

    uint64_t revision = 0;
    if (cache) {
        int64_t now = cache_now(cache);
        pthread_mutex_lock(&cache->mutex);
        bare_status status = cache_read(cache, key, now, result);
        revision = cache->revision;
        pthread_mutex_unlock(&cache->mutex);
        if (status != BARE_NOT_FOUND) return status;
    }

    bare_cache_buffer loaded = *result;
    bare_status status = load(context, &loaded);
    if (status == BARE_OK || status == BARE_TOO_LARGE) result->len = loaded.len;
    if (status != BARE_OK) return status;
    if (result->len > result->capacity) return BARE_TOO_LARGE;

    if (cache) {
        int64_t now = cache_now(cache);
        pthread_mutex_lock(&cache->mutex);
        /* A concurrent invalidation or explicit put wins over an older load.
         * Another load may already have published a live value for this key. */
        if (cache->revision == revision && !cache_live_entry(cache, key, now))
            (void)cache_store(cache, key, (bare_str){result->data, result->len}, ttl_seconds, now);
        pthread_mutex_unlock(&cache->mutex);
    }
    return BARE_OK;
}

bare_status bare_cache_forget(bare_cache *cache, bare_str key)
{
    if (!valid_key(key)) return BARE_INVALID;
    if (!cache) return BARE_OK;
    pthread_mutex_lock(&cache->mutex);
    ++cache->revision;
    cache_entry *entry = cache_find(cache, key);
    if (entry) cache_remove(cache, entry);
    pthread_mutex_unlock(&cache->mutex);
    return BARE_OK;
}

static bare_status driver_get(void *context, bare_str key, char *output, size_t size, size_t *length)
{
    bare_cache *cache = context;
    int64_t now = cache_now(cache);
    bare_cache_buffer result = {.data = output, .capacity = size};
    pthread_mutex_lock(&cache->mutex);
    bare_status status = cache_read(cache, key, now, &result);
    pthread_mutex_unlock(&cache->mutex);
    *length = result.len;
    return status;
}

static bare_status driver_put(void *context, bare_str key, bare_str value, unsigned ttl)
{
    bare_cache *cache = context;
    int64_t now = cache_now(cache);
    pthread_mutex_lock(&cache->mutex);
    bare_status status = cache_store(cache, key, value, ttl, now);
    if (status == BARE_OK) ++cache->revision;
    pthread_mutex_unlock(&cache->mutex);
    return status;
}

bare_cache_driver bare_cache_interface(bare_cache *cache)
{
    if (!cache) return (bare_cache_driver){0};
    return (bare_cache_driver){.context = cache, .get = driver_get, .put = driver_put};
}

bare_status bare_cache_get(const bare_cache_driver *driver, bare_str key, char *out, size_t capacity,
                           size_t *length)
{
    if (!driver || !driver->get || !valid_key(key) || (capacity && !out) || !length)
        return BARE_INVALID;
    return driver->get(driver->context, key, out, capacity, length);
}

bare_status bare_cache_put(const bare_cache_driver *driver, bare_str key, bare_str value, unsigned ttl)
{
    if (!driver || !driver->put || !valid_key(key) || (value.len && !value.data) || !ttl)
        return BARE_INVALID;
    return driver->put(driver->context, key, value, ttl);
}
