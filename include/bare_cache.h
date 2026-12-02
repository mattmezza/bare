#ifndef BARE_CACHE_H
#define BARE_CACHE_H

#include "bare_jobs.h"

typedef struct bare_cache bare_cache;

typedef struct {
    size_t entries;   /* Default 64, maximum 10,000. */
    size_t bytes;     /* Value budget. Default 64 KiB, maximum 64 MiB. */
    bare_clock clock; /* NULL now uses monotonic seconds. Custom clocks must be thread-safe. */
} bare_cache_options;

/* One cache per app is typical. NULL options select defaults. The cache
 * copies options and borrows the clock context. Close after all callers
 * finish. Opening a cache creates no background thread. */
bare_status bare_cache_open(const bare_cache_options *, bare_cache **);
void bare_cache_close(bare_cache *);

typedef struct {
    void *data;
    size_t capacity, len;
} bare_cache_buffer;

/* Called synchronously on the caller's thread with no cache lock held.
 * Write up to capacity bytes at data and set len to the number written.
 * If the buffer is too small, return BARE_TOO_LARGE and set len to the
 * required size if known. The buffer and context are borrowed for this call. */
typedef bare_status (*bare_cache_loader)(void *context, bare_cache_buffer *);

/* Copy a live value into the caller's buffer, or run load on a miss and
 * remember its successful result for ttl_seconds (a positive duration).
 * Key bytes stay unchanged through the call. Keys are nonempty, contain
 * no NUL bytes and are at most 128 bytes.
 * Values are binary. len is zero on failure except for BARE_TOO_LARGE.
 * Load failures propagate. Cache capacity and insertion failures leave a
 * successful load usable. NULL cache runs the same loader without storage.
 * Concurrent misses may run load more than once. Call from a worker when
 * load can block. The cache retains no pointer to the result or context. */
bare_status bare_cache_remember(bare_cache *, bare_str key, unsigned ttl_seconds,
                                bare_cache_loader load, void *context, bare_cache_buffer *result);

/* Remove a key after committing a change at the source. A call that already
 * started loading may return its result to its caller. It cannot publish it
 * into the cache after this invalidation. Forgetting a missing key still
 * invalidates a pending fill. A NULL cache is a successful no-op. Applies
 * to this instance only. */
bare_status bare_cache_forget(bare_cache *, bare_str key);

typedef struct {
    void *context;
    bare_status (*get)(void *, bare_str key, char *out, size_t capacity, size_t *length);
    bare_status (*put)(void *, bare_str key, bare_str value, unsigned ttl_seconds);
} bare_cache_driver;

/* Low-level driver calls run on the caller's thread. The interface borrows
 * the cache. Put copies bytes and get copies into caller-owned storage. An
 * absent key returns BARE_NOT_FOUND, a short buffer returns BARE_TOO_LARGE
 * with the required size. A replacement becomes visible to other workers
 * when put succeeds. */
bare_cache_driver bare_cache_interface(bare_cache *);
bare_status bare_cache_get(const bare_cache_driver *, bare_str key, char *, size_t, size_t *);
bare_status bare_cache_put(const bare_cache_driver *, bare_str key, bare_str value, unsigned ttl);

#endif
