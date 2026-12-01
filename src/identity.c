#include "bare_identity.h"

#include <string.h>

static bool valid(bare_str value, size_t maximum)
{
    return value.data && value.len && value.len <= maximum &&
           !memchr(value.data, 0, value.len);
}

bare_status bare_identity_verify(const bare_identity_provider *provider, bare_request *request,
                                 bare_verified_identity *identity)
{
    if (!identity) return BARE_INVALID;
    *identity = (bare_verified_identity){0};
    if (!provider || !provider->get || !request) return BARE_INVALID;
    bare_status status = provider->get(provider->context, request, identity);
    if (status == BARE_OK && (!valid(identity->issuer, 255) || !valid(identity->subject, 255) ||
        !valid(identity->email, 254) || identity->authenticated_at < 0))
        status = BARE_UNAUTHENTICATED;
    if (status != BARE_OK) *identity = (bare_verified_identity){0};
    return status;
}
