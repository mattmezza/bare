#ifndef BARE_SECRETS_H
#define BARE_SECRETS_H
#include "bare.h"

enum { BARE_SECRET_VERSION_LIMIT = 24, BARE_SECRET_MAC_LENGTH = 32 };
typedef struct { bare_str version, material; } bare_secret_key;
typedef struct {
    bare_secret_key active;
    const bare_secret_key *previous;
    size_t previous_count; /* Up to seven earlier or staged keys. */
} bare_secret_ring;

/* App-owned immutable configuration. Materials are 32–128 bytes and can
 * be binary. IDs contain lowercase ASCII, digits or hyphens. The ring and
 * all views must outlive callers. Never persist or log material. */
bare_status bare_secret_check(const bare_secret_ring *);
bool bare_secret_version_valid(bare_str);
bool bare_secret_has(const bare_secret_ring *, bare_str version);
/* HMAC-SHA-256 with the specified version, or active for an empty version.
 * Input is borrowed and output is caller-owned. Unknown versions return
 * BARE_NOT_FOUND. On any failure the output is zeroed. Use one ring per purpose. */
bare_status bare_secret_mac(const bare_secret_ring *, bare_str version, bare_str data,
                             unsigned char out[BARE_SECRET_MAC_LENGTH]);

#endif
