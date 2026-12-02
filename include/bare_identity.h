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

/* Extract a signed authentication time from an ID token already verified
 * by the trusted broker and delivered over its authenticated hop. This
 * checks claim agreement with identity and token expiry, but delegates
 * signature, audience and protocol validation to the broker. */
bare_status bare_identity_broker_time(bare_str verified_token, bare_verified_identity *, int64_t now);

#endif
