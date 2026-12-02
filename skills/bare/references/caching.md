# Cache a read

Open a shared `bare_cache` once in app state with `bare_cache_open(NULL, &app.cache)`. In a handler or service, pass the key, TTL in seconds, loader, loader context and caller-owned buffer to `bare_cache_remember()`. The loader fills the bytes and sets `out->len`. It runs synchronously on a miss and can run concurrently in two requests. Return loader failures to the request and keep mutations outside the loader.

Check current access before serving cached data. Build keys from trusted representation inputs, for example workspace, language, filter and revision. Invalidate the affected key with `bare_cache_forget()` after the source write commits. Local invalidation applies to one cache instance. Use a suitably short TTL for data written by another process, or use an authoritative revision in the key. Close the cache after workers finish.

Run `make cache-example` from the bare framework checkout to verify the [catalog route example](../../../examples/cache/main.c). It exercises a first load, a cache hit and the first load after invalidation. Use `.clock` in `bare_cache_options` to test expiry without sleeping. [Caching guide](../../../docs/caching.md) · [Public API](../../../include/bare_cache.h)
