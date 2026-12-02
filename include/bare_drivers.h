#ifndef BARE_DRIVERS_H
#define BARE_DRIVERS_H
#include "bare_jobs.h"

typedef struct {
    void *context;
    bare_status (*get)(void *, bare_str key, char *out, size_t capacity, size_t *length);
    bare_status (*put)(void *, bare_str key, bare_str value, unsigned ttl_seconds);
} bare_cache_driver;

typedef struct bare_cache bare_cache;
typedef struct { size_t entries, bytes; bare_clock clock; } bare_cache_options;

/* Shared between workers. The app closes after all users finish. Keys and
 * values copy on put. Get copies into caller-owned storage. */
bare_status bare_cache_open(const bare_cache_options *, bare_cache **);
bare_cache_driver bare_cache_interface(bare_cache *);
void bare_cache_close(bare_cache *);
bare_status bare_cache_get(const bare_cache_driver *, bare_str key, char *, size_t, size_t *);
bare_status bare_cache_put(const bare_cache_driver *, bare_str key, bare_str value, unsigned ttl);

typedef bare_status (*bare_blob_source)(void *, char *bytes, size_t capacity, size_t *read);
typedef bare_status (*bare_blob_sink)(void *, bare_str bytes);

typedef struct {
    void *context;
    bare_status (*put)(void *, const bare_request *, bare_str key, size_t, bare_blob_source, void *);
    bare_status (*get)(void *, const bare_request *, bare_str key, bare_blob_sink, void *);
    size_t max_bytes;
    bare_status (*remove)(void *, const bare_request *, bare_str key);
} bare_blob_driver;

typedef struct bare_local_blobs bare_local_blobs;
/* Calls and streaming callbacks are synchronous and run on the caller thread.
 * Source fills at most capacity. Sink views live until its callback returns.
 * Local publication is atomic. Concurrent writers replace the full object. */
bare_status bare_blob_put(const bare_blob_driver *, const bare_request *, bare_str key, size_t,
                           bare_blob_source, void *);
bare_status bare_blob_get(const bare_blob_driver *, const bare_request *, bare_str key,
                           bare_blob_sink, void *);
/* Remove can be retried. A missing object may return BARE_NOT_FOUND. */
bare_status bare_blob_remove(const bare_blob_driver *, const bare_request *, bare_str key);
bare_status bare_local_blobs_open(const char *directory, size_t max_bytes, bare_local_blobs **);
bare_blob_driver bare_local_blobs_interface(bare_local_blobs *);
/* Caller owns the returned descriptor. Open and remove are synchronous. A
 * descriptor already opened for a download survives removal of the key. */
bare_status bare_local_blob_open(bare_local_blobs *, bare_str key, int *fd);
bare_status bare_local_blob_remove(bare_local_blobs *, bare_str key);
void bare_local_blobs_close(bare_local_blobs *);

typedef struct { bare_str from, to, subject, body; } bare_mail;
typedef struct {
    void *context;
    bare_status (*send)(void *, const bare_request *, const bare_mail *);
} bare_mail_driver;

/* Checks the plain addr-spec subset supported by the SMTP driver. */
bool bare_mail_address(bare_str);
bare_status bare_mail_send(const bare_mail_driver *, const bare_request *, const bare_mail *);

/* Optional libcurl adapters. The host initializes libcurl before making
 * instances and keeps options and their strings alive until calls finish.
 * Configure an https:// S3 bucket base. SMTP accepts smtps:// for implicit
 * TLS and smtp:// for mandatory STARTTLS. Both verify the peer. */
typedef struct {
    const char *endpoint, *username, *password, *ca_file;
    unsigned timeout_ms;
} bare_curl_endpoint;

typedef struct {
    bare_curl_endpoint connection;
    const char *region;
    size_t max_bytes;
} bare_s3_options;

bare_status bare_curl_s3(const bare_s3_options *, bare_blob_driver *);
bare_status bare_curl_smtp(const bare_curl_endpoint *, bare_mail_driver *);
/* Authenticate and issue SMTP NOOP over verified TLS. Sends no message. */
bare_status bare_curl_smtp_check(const bare_curl_endpoint *);
const char *bare_curl_version(void); /* NULL when the optional adapter is omitted. */
/* Standalone hosts call once before creating threads and once after joining
 * them. A host that already owns libcurl's lifetime uses its existing calls. */
bare_status bare_curl_init(void);
void bare_curl_cleanup(void);
#endif
