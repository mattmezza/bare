#ifndef BARE_SESSION_H
#define BARE_SESSION_H

#include "bare_db.h"

/* Include this schema in an app migration. Apps may add a foreign key on
 * user_id when they own a local user table. No workspace data is needed. */
#define BARE_SESSION_SCHEMA \
    "CREATE TABLE sessions (digest TEXT PRIMARY KEY, user_id INTEGER NOT NULL," \
    " csrf TEXT NOT NULL, expires_at INTEGER NOT NULL) STRICT;"

enum { BARE_SECRET_LENGTH = 64, BARE_SECRET_BUFFER = 65 };

typedef struct {
    char token[BARE_SECRET_BUFFER], digest[BARE_SECRET_BUFFER], csrf[BARE_SECRET_BUFFER];
} bare_session_ticket;

typedef struct {
    int64_t user_id, expires_at;
    char csrf[BARE_SECRET_BUFFER];
} bare_session_record;

/* Caller supplies storage. Secrets are 32 random bytes as lowercase hex.
 * Digests are SHA-256 of the encoded token. */
bare_status bare_secret_generate(char [BARE_SECRET_BUFFER]);
bool bare_secret_digest(bare_str token, char [BARE_SECRET_BUFFER]);
bare_status bare_session_prepare(bare_session_ticket *);
void bare_session_clear(bare_session_ticket *);

/* Synchronous on the calling thread with caller-owned tx and buffers.
 * Prepare before taking a write transaction. Send the token only after
 * commit. The database stores only the digest and CSRF token. Read and
 * revoke take the digest so callers can discard the raw token early. */
bare_status bare_session_create(bare_tx *, const bare_session_ticket *, int64_t user_id, int64_t expires_at);
bare_status bare_session_read(bare_tx *, bare_str digest, int64_t now, bare_session_record *);
/* With now=0, revoke even if expired. The caller can detect one-time
 * consumption using removed, then enlist a replacement in the same tx. */
bare_status bare_session_revoke(bare_tx *, bare_str digest, int64_t user_id, int64_t now, bool *removed);
bool bare_session_csrf(const char expected[BARE_SECRET_BUFFER], bare_str submitted);

/* Set from the verified session in the app guard, never from request input.
 * Copies a 64-character lowercase hex token into request-owned storage.
 * Read on the request worker. The returned view lives through dispatch. */
bare_status bare_request_set_csrf(bare_request *, bare_str token);
bare_str bare_request_csrf(const bare_request *);

#endif
