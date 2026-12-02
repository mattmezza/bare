---
description: Cache expensive reads in bare with one call, bounded memory, TTL and explicit invalidation.
---

# Cache an expensive read

Use `bare_cache_remember()` when requests repeatedly need the same value and the value can be recomputed on demand. Good first candidates are a public catalog, reference data and expensive report summaries. Open a cache once in your app state. In a handler or service, supply the key, the time it can be reused, and the function that reads or computes it.

## A public catalog in one call

This is the handler from the [runnable example](../examples/cache/main.c). `load_catalog` fills the caller's buffer and sets its length. In an application, that function could query SQLite, encode a JSON document or compute a summary.

```c
static const char catalog_key[] = "catalog:public:v1";

static bare_response *catalog_show(bare_request *request)
{
    catalog_app *app = bare_request_app_context(request);
    char body[256];
    bare_cache_buffer result = {.data = body, .capacity = sizeof(body)};
    bare_status status = bare_cache_remember(app->cache, BARE_STR(catalog_key), 30,
                                             load_catalog, app, &result);
    if (status != BARE_OK) return bare_error(request, status);
    return bare_reply(request, 200, "text/plain; charset=utf-8", (bare_str){body, result.len});
}
```

From the bare source checkout, run `make cache-example`. It uses the real route dispatcher and counts how often the source is read.

| Request | What bare does | Total source calls |
| --- | --- | ---: |
| First GET | Run the loader and keep a copy for up to 30 seconds | 1 |
| Second GET | Copy the saved bytes into the handler's buffer | 1 |
| First GET after the catalog changes and its key is forgotten | Read and save the updated catalog | 2 |

## Open it once and give it a budget

Call `bare_cache_open(NULL, &app.cache)` before starting workers and call `bare_cache_close(app.cache)` after they have stopped. The defaults are 64 entries and 64 KiB of stored values. Set `.entries` and `.bytes` in `bare_cache_options` to tune those ceilings. bare reserves entry metadata at open, allocates key and value storage as entries are inserted, and evicts expired or older entries when a budget is reached. Keys and metadata take additional bounded space. There is no cache thread or network dependency. You can pass a `NULL` cache to run the same loader directly.

The loader runs synchronously on the caller's thread. Keep blocking loads on workers. Cache hits copy bytes into the supplied buffer. A returned value may contain zeros, so use its recorded length. A short buffer yields `BARE_TOO_LARGE` and reports the required size when known. A value larger than the cache budget can still be returned if it fits the caller's buffer. Loader errors reach the caller, and only successful loads can be saved. Concurrent misses can call the loader more than once, so use it for side-effect-free reads.

## Invalidate after the write commits

Call `bare_cache_forget(app.cache, BARE_STR(catalog_key))` after committing a catalog update. A miss that was already loading may finish for its caller. Its result cannot refill the cache after the invalidation. Keep the TTL short enough for any staleness your feature can tolerate. Each process has its own cache, so a write from a separate worker or replica can leave another process's entry live through its TTL. When every reader needs a fresh version, read the database directly or include a revision read from the authoritative data source in the cache key.

## Keep authorization on the request path

Choose a key for one representation. Include any inputs that can change it, such as a workspace ID, language, filter, page or revision. Cache data shared by authorized readers when possible. Check current access before reading from the cache, and leave decisions such as membership, revocation and resource ownership to the service. If the data varies by reader, scope it by a trusted reader identity as well, or read directly from the source.

This guide covers cached values inside the server. HTTP cache behavior is controlled separately through response headers, including the runtime's private defaults for protected responses. See [HTTP and middleware](http.md) and the [public cache API](../include/bare_cache.h).
