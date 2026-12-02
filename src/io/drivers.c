#include "bare_drivers.h"
#include "bare_webhook.h"

#include <errno.h>
#include <fcntl.h>
#include <openssl/rand.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    char key[129];
    char *data;
    size_t length;
    int64_t expiry;
    uint64_t sequence;
} cache_entry;

struct bare_cache {
    pthread_mutex_t mutex;
    bare_cache_options options;
    cache_entry *entries;
    size_t used;
    uint64_t sequence;
};

bare_status bare_cache_open(const bare_cache_options *options, bare_cache **out)
{
    if (!out) return BARE_INVALID;
    *out = NULL;
    if (!options || !options->entries || options->entries > 10000 ||
        !options->bytes || options->bytes > 64 * 1024 * 1024 || !options->clock.now)
        return BARE_INVALID;
    bare_cache *cache = calloc(1, sizeof(*cache));
    if (!cache) return BARE_INTERNAL;
    cache->options = *options;
    cache->entries = calloc(options->entries, sizeof(*cache->entries));
    if (!cache->entries || pthread_mutex_init(&cache->mutex, NULL)) {
        free(cache->entries);
        free(cache);
        return BARE_INTERNAL;
    }
    *out = cache;
    return BARE_OK;
}

static bool valid_key(bare_str key)
{
    return key.data && key.len && key.len <= 128 && !memchr(key.data, 0, key.len);
}

static cache_entry *cache_find(bare_cache *cache, bare_str key)
{
    for (size_t i = 0; i < cache->options.entries; ++i) {
        cache_entry *entry = &cache->entries[i];
        if (key.len == strlen(entry->key) && !memcmp(entry->key, key.data, key.len)) return entry;
    }
    return NULL;
}

static void cache_remove(bare_cache *cache, cache_entry *entry)
{
    cache->used -= entry->length;
    free(entry->data);
    *entry = (cache_entry){0};
}

static cache_entry *oldest(bare_cache *cache, bool allow_free, int64_t now)
{
    cache_entry *selected = NULL;
    for (size_t i = 0; i < cache->options.entries; ++i) {
        cache_entry *entry = &cache->entries[i];
        if (!entry->key[0]) {
            if (allow_free) return entry;
            continue;
        }
        if (entry->expiry <= now) return entry;
        if (!selected || entry->sequence < selected->sequence) selected = entry;
    }
    return selected;
}

static bare_status cache_get(void *context, bare_str key, char *output, size_t size, size_t *length)
{
    bare_cache *cache = context;
    int64_t now = cache->options.clock.now(cache->options.clock.context);
    pthread_mutex_lock(&cache->mutex);
    cache_entry *entry = cache_find(cache, key);
    if (entry && entry->expiry <= now) {
        cache_remove(cache, entry);
        entry = NULL;
    }
    bare_status status = BARE_NOT_FOUND;
    *length = 0;
    if (entry) {
        *length = entry->length;
        status = size < entry->length ? BARE_TOO_LARGE : BARE_OK;
        if (status == BARE_OK && entry->length) memcpy(output, entry->data, entry->length);
    }
    pthread_mutex_unlock(&cache->mutex);
    return status;
}

static bare_status cache_put(void *context, bare_str key, bare_str value, unsigned ttl)
{
    bare_cache *cache = context;
    if (value.len > cache->options.bytes) return BARE_TOO_LARGE;
    int64_t now = cache->options.clock.now(cache->options.clock.context);
    if (now > INT64_MAX - ttl) return BARE_INVALID;
    char *data = malloc(value.len ? value.len : 1);
    if (!data) return BARE_INTERNAL;
    if (value.len) memcpy(data, value.data, value.len);
    pthread_mutex_lock(&cache->mutex);
    cache_entry *entry = cache_find(cache, key);
    if (entry) cache_remove(cache, entry);
    while (value.len > cache->options.bytes - cache->used)
        cache_remove(cache, oldest(cache, false, now));
    if (!entry) entry = oldest(cache, true, now);
    cache_remove(cache, entry);
    memcpy(entry->key, key.data, key.len);
    entry->data = data;
    entry->length = value.len;
    entry->expiry = now + ttl;
    entry->sequence = ++cache->sequence;
    cache->used += value.len;
    pthread_mutex_unlock(&cache->mutex);
    return BARE_OK;
}

bare_cache_driver bare_cache_interface(bare_cache *cache)
{
    return (bare_cache_driver){cache, cache_get, cache_put};
}

void bare_cache_close(bare_cache *cache)
{
    if (!cache) return;
    for (size_t i = 0; i < cache->options.entries; ++i) free(cache->entries[i].data);
    free(cache->entries);
    pthread_mutex_destroy(&cache->mutex);
    free(cache);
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

struct bare_local_blobs { int directory; size_t max_bytes; };

static bool blob_key(bare_str key)
{
    if (!valid_key(key) || key.data[0] == '.') return false;
    for (size_t i = 0; i < key.len; ++i) {
        if (!strchr("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz-_.", key.data[i]))
            return false;
    }
    return true;
}

static bool stop(const bare_request *request)
{
    return request && bare_request_cancelled(request);
}

bare_status bare_blob_put(const bare_blob_driver *driver, const bare_request *request, bare_str key,
                           size_t size, bare_blob_source source, void *context)
{
    if (!driver || !driver->put || !source || !blob_key(key)) return BARE_INVALID;
    if (size > driver->max_bytes) return BARE_TOO_LARGE;
    if (stop(request)) return BARE_CANCELLED;
    return driver->put(driver->context, request, key, size, source, context);
}

bare_status bare_blob_get(const bare_blob_driver *driver, const bare_request *request, bare_str key,
                           bare_blob_sink sink, void *context)
{
    if (!driver || !driver->get || !sink || !blob_key(key)) return BARE_INVALID;
    if (stop(request)) return BARE_CANCELLED;
    return driver->get(driver->context, request, key, sink, context);
}

bare_status bare_blob_remove(const bare_blob_driver *driver, const bare_request *request, bare_str key)
{
    if (!driver || !driver->remove || !blob_key(key)) return BARE_INVALID;
    if (stop(request)) return BARE_CANCELLED;
    return driver->remove(driver->context, request, key);
}

bare_status bare_local_blobs_open(const char *directory, size_t max_bytes, bare_local_blobs **out)
{
    if (!out) return BARE_INVALID;
    *out = NULL;
    if (!directory || !max_bytes || max_bytes > INT64_MAX) return BARE_INVALID;
    int fd = open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return BARE_IO;
    bare_local_blobs *local = malloc(sizeof(*local));
    if (!local) {
        close(fd);
        return BARE_INTERNAL;
    }
    *local = (bare_local_blobs){fd, max_bytes};
    *out = local;
    return BARE_OK;
}

void bare_local_blobs_close(bare_local_blobs *local)
{
    if (!local) return;
    close(local->directory);
    free(local);
}

static bool write_all(int fd, const char *bytes, size_t size)
{
    while (size) {
        ssize_t count = write(fd, bytes, size);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        size -= (size_t)count;
        bytes += count;
    }
    return true;
}

static bare_status receive_blob(int fd, const bare_request *request, size_t size,
                                bare_blob_source source, void *context)
{
    char buffer[8192];
    while (size) {
        if (stop(request)) return BARE_CANCELLED;
        size_t capacity = size < sizeof(buffer) ? size : sizeof(buffer);
        size_t count = 0;
        bare_status status = source(context, buffer, capacity, &count);
        if (status != BARE_OK) return status;
        if (!count || count > capacity) return BARE_BAD_INPUT;
        if (!write_all(fd, buffer, count)) return BARE_IO;
        size -= count;
    }
    return BARE_OK;
}

static bare_status local_put(void *handle, const bare_request *request, bare_str key, size_t size,
                             bare_blob_source source, void *context)
{
    bare_local_blobs *local = handle;
    unsigned char random[16];
    if (RAND_bytes(random, sizeof(random)) != 1) return BARE_INTERNAL;
    char temporary[34] = ".";
    char name[129] = {0};
    memcpy(name, key.data, key.len);
    for (size_t i = 0; i < sizeof(random); ++i) snprintf(temporary + 1 + i * 2, 3, "%02x", random[i]);
    int fd = openat(local->directory, temporary, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return BARE_IO;
    bare_status status = receive_blob(fd, request, size, source, context);
    if (status == BARE_OK && fsync(fd)) status = BARE_IO;
    if (close(fd) && status == BARE_OK) status = BARE_IO;
    if (status == BARE_OK && stop(request)) status = BARE_CANCELLED;
    if (status == BARE_OK) {
        if (renameat(local->directory, temporary, local->directory, name) || fsync(local->directory))
            status = BARE_IO;
    }
    if (status != BARE_OK) unlinkat(local->directory, temporary, 0);
    return status;
}

bare_status bare_local_blob_open(bare_local_blobs *local, bare_str key, int *out)
{
    if (!out) return BARE_INVALID;
    *out = -1;
    if (!local || !blob_key(key)) return BARE_INVALID;
    char name[129] = {0};
    memcpy(name, key.data, key.len);
    int fd = openat(local->directory, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return errno == ENOENT ? BARE_NOT_FOUND : BARE_IO;
    struct stat info;
    bare_status status = BARE_OK;
    if (fstat(fd, &info) || !S_ISREG(info.st_mode) || info.st_size < 0) status = BARE_IO;
    else if ((uint64_t)info.st_size > local->max_bytes) status = BARE_TOO_LARGE;
    if (status == BARE_OK) *out = fd;
    else close(fd);
    return status;
}

bare_status bare_local_blob_remove(bare_local_blobs *local, bare_str key)
{
    if (!local || !blob_key(key)) return BARE_INVALID;
    char name[129] = {0};
    memcpy(name, key.data, key.len);
    if (unlinkat(local->directory, name, 0)) return errno == ENOENT ? BARE_NOT_FOUND : BARE_IO;
    return fsync(local->directory) == 0 ? BARE_OK : BARE_IO;
}

static bare_status local_get(void *handle, const bare_request *request, bare_str key,
                             bare_blob_sink sink, void *context)
{
    bare_local_blobs *local = handle;
    int fd;
    bare_status status = bare_local_blob_open(local, key, &fd);
    if (status != BARE_OK) return status;
    char output[8192];
    size_t actual = 0;
    while (status == BARE_OK) {
        if (stop(request)) { status = BARE_CANCELLED; break; }
        ssize_t count = read(fd, output, sizeof(output));
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) status = BARE_IO;
        if (count <= 0) break;
        if ((size_t)count > local->max_bytes - actual) { status = BARE_TOO_LARGE; break; }
        status = sink(context, (bare_str){output, (size_t)count});
        actual += (size_t)count;
    }
    close(fd);
    return status;
}

static bare_status local_remove(void *context, const bare_request *request, bare_str key)
{
    (void)request;
    return bare_local_blob_remove(context, key);
}

bare_blob_driver bare_local_blobs_interface(bare_local_blobs *local)
{
    return (bare_blob_driver){.context = local, .put = local_put, .get = local_get,
        .max_bytes = local->max_bytes, .remove = local_remove};
}

static bool mail_header(bare_str header, size_t limit)
{
    if (!header.data || !header.len || header.len > limit) return false;
    for (size_t i = 0; i < header.len; ++i) {
        unsigned char c = (unsigned char)header.data[i];
        if (c < 32 || c == 127) return false;
    }
    return true;
}

bool bare_mail_address(bare_str value)
{
    if (!value.data || value.len < 3 || value.len > 254) return false;
    bool at = false;
    for (size_t i = 0; i < value.len; ++i) {
        char ch = value.data[i];
        if (ch == '@' && !at && i && i + 1 < value.len) at = true;
        else if (!ch || !strchr("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz.+_-", ch))
            return false;
    }
    return at;
}

bare_status bare_mail_send(const bare_mail_driver *driver, const bare_request *request, const bare_mail *mail)
{
    if (!driver || !driver->send || !mail || !mail_header(mail->from, 254) ||
        !mail_header(mail->to, 254) || !mail_header(mail->subject, 240) ||
        (mail->body.len && !mail->body.data)) return BARE_INVALID;
    if (mail->body.len > 65536) return BARE_TOO_LARGE;
    if (stop(request)) return BARE_CANCELLED;
    return driver->send(driver->context, request, mail);
}

#ifndef BARE_ENABLE_CURL
bare_status bare_curl_s3(const bare_s3_options *options, bare_blob_driver *driver)
{
    (void)options;
    if (driver) *driver = (bare_blob_driver){0};
    return BARE_INVALID;
}

bare_status bare_curl_smtp(const bare_curl_endpoint *options, bare_mail_driver *driver)
{
    (void)options;
    if (driver) *driver = (bare_mail_driver){0};
    return BARE_INVALID;
}

bare_status bare_curl_smtp_check(const bare_curl_endpoint *options)
{
    (void)options;
    return BARE_INVALID;
}

const char *bare_curl_version(void) { return NULL; }
bare_status bare_curl_init(void) { return BARE_INVALID; }
void bare_curl_cleanup(void) {}

bare_status bare_curl_webhook(const bare_curl_endpoint *config, bare_webhook_driver *driver)
{
    (void)config;
    if (driver) *driver = (bare_webhook_driver){0};
    return BARE_INVALID;
}
#endif
