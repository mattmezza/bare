#include "bare_identity.h"

#include <openssl/evp.h>
#include <string.h>
#include <yyjson.h>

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

static size_t payload(bare_str token, unsigned char *out)
{
    if (!valid(token, 8192)) return 0;
    const char *first = memchr(token.data, '.', token.len);
    if (!first || first == token.data) return 0;
    size_t remaining = token.len - (size_t)(first + 1 - token.data);
    const char *last = memchr(first + 1, '.', remaining);
    if (!last || last + 1 == token.data + token.len || memchr(last + 1, '.', (size_t)(token.data + token.len - last - 1)))
        return 0;
    size_t length = (size_t)(last - first - 1);
    unsigned char encoded[8192];
    if (!length || length % 4 == 1) return 0;
    for (size_t i = 0; i < length; ++i) {
        unsigned char c = (unsigned char)first[i + 1];
        if (c == '-') c = '+';
        else if (c == '_') c = '/';
        else if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')))
            return 0;
        encoded[i] = c;
    }
    size_t padded = length;
    while (padded % 4) encoded[padded++] = '=';
    int decoded = EVP_DecodeBlock(out, encoded, (int)padded);
    return decoded > 0 ? (size_t)decoded - (padded - length) : 0;
}

static bool claim_is(yyjson_val *root, const char *claim, bare_str expected)
{
    yyjson_val *value = yyjson_obj_get(root, claim);
    return expected.data && yyjson_equals_strn(value, expected.data, expected.len);
}

bare_status bare_identity_broker_time(bare_str token, bare_verified_identity *identity, int64_t now)
{
    if (!identity) return BARE_INVALID;
    identity->authenticated_at = 0;
    unsigned char decoded[6144];
    size_t length = payload(token, decoded);
    if (!length) return BARE_UNAUTHENTICATED;
    yyjson_doc *document = yyjson_read((const char *)decoded, length, 0);
    yyjson_val *root = yyjson_doc_get_root(document);
    yyjson_val *auth_time = yyjson_obj_get(root, "auth_time");
    yyjson_val *expiry = yyjson_obj_get(root, "exp");
    if (claim_is(root, "iss", identity->issuer) && claim_is(root, "sub", identity->subject) &&
        claim_is(root, "email", identity->email) && yyjson_get_bool(yyjson_obj_get(root, "email_verified")) &&
        yyjson_is_int(auth_time) && yyjson_is_int(expiry) && yyjson_get_sint(expiry) > now) {
        int64_t seconds = yyjson_get_sint(auth_time);
        if (seconds > 0 && seconds <= now) identity->authenticated_at = seconds;
    }
    yyjson_doc_free(document);
    return identity->authenticated_at ? BARE_OK : BARE_UNAUTHENTICATED;
}
