#ifndef BARE_IDENTITY_H
#define BARE_IDENTITY_H

#include "bare.h"

typedef struct {
    bare_str issuer, subject, email;
    /* UTC epoch seconds for a verified authentication time. Zero if the
     * provider cannot attest freshness for a sensitive account operation. */
    int64_t authenticated_at;
} bare_verified_identity;

/* Provider callbacks run on the calling worker. Success attests issuer,
 * subject, verified contact email, and protocol correlation. Returned views
 * are request-owned or provider-owned through the current callback. A
 * provider must derive freshness from a verified assertion it controls. */
typedef bare_status (*bare_identity_get)(void *, bare_request *, bare_verified_identity *);
typedef struct { bare_identity_get get; void *context; } bare_identity_provider;
bare_status bare_identity_verify(const bare_identity_provider *, bare_request *,
                                 bare_verified_identity *);

#endif
