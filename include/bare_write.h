#ifndef BARE_WRITE_H
#define BARE_WRITE_H
#include "bare_db.h"

/* A revision is an app-issued, strong validator of 32 lowercase hex digits.
 * Set it on a successful detail response. Compare inside the same write
 * transaction as current authorization and the mutation. A form supplies its
 * hidden revision instead of an If-Match header. Views are borrowed. */
bool bare_revision_valid(bare_str revision);
bare_status bare_revision_match(bare_str submitted, bare_str current);
bare_status bare_if_match(const bare_request *, bare_str current);
bare_status bare_response_revision(bare_response *, bare_str revision);

enum { BARE_FINGERPRINT_BYTES = 32, BARE_WRITE_RESULT_LIMIT = 2048 };
typedef struct {
    bare_str scope;       /* Trusted namespace plus principal, up to 128 bytes. */
    bare_str key;         /* Client's idempotency key, 1–128 visible ASCII bytes. */
    const unsigned char *fingerprint; /* Exactly BARE_FINGERPRINT_BYTES. */
    int64_t now;          /* UTC epoch seconds. */
    unsigned ttl_seconds; /* 1 second to 7 days. */
} bare_idempotency;

typedef struct {
    char bytes[BARE_WRITE_RESULT_LIMIT]; /* Application-defined replay bytes. */
    size_t length;
    bool replayed;
} bare_write_result;

/* The caller owns a write transaction and checks current access before using
 * a replay (including access to any data in the snapshot). On the first use,
 * execute runs synchronously on the transaction thread and fills the result.
 * Pass its return status to the transaction boundary so failures roll back.
 * Only a successful result is stored. Different input under the same live key
 * returns BARE_CONFLICT. The schema is in the team starter's migration. */
typedef bare_status (*bare_write_once)(bare_tx *, void *, bare_write_result *);
bare_status bare_idempotent_write(bare_tx *, const bare_idempotency *, bare_write_once,
                                  void *, bare_write_result *);
/* SHA-256 of the method, path, query, If-Match, media type and body of a buffered
 * request, with independently framed fields. Keys and credentials are excluded.
 * For other inputs supply an application fingerprint with equivalent framing. */
bare_status bare_write_fingerprint(const bare_request *, unsigned char out[BARE_FINGERPRINT_BYTES]);

#endif
