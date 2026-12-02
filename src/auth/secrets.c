#include "bare_secrets.h"

#include <openssl/crypto.h>
#include <openssl/hmac.h>
#include <string.h>

bool bare_secret_version_valid(bare_str version)
{
    if (!version.data || !version.len || version.len > BARE_SECRET_VERSION_LIMIT) return false;
    for (size_t i = 0; i < version.len; ++i) {
        unsigned char byte = (unsigned char)version.data[i];
        if (!(byte >= 'a' && byte <= 'z') && !(byte >= '0' && byte <= '9') && byte != '-') return false;
    }
    return true;
}

static bool same_version(bare_str first, bare_str second)
{
    return first.len == second.len && !memcmp(first.data, second.data, first.len);
}

static bool key_valid(const bare_secret_key *key)
{
    return bare_secret_version_valid(key->version) && key->material.data &&
        key->material.len >= 32 && key->material.len <= 128;
}

bare_status bare_secret_check(const bare_secret_ring *ring)
{
    if (!ring || !key_valid(&ring->active) ||
        ring->previous_count > 7 || (ring->previous_count && !ring->previous)) return BARE_INVALID;
    for (size_t i = 0; i < ring->previous_count; ++i) {
        const bare_secret_key *key = &ring->previous[i];
        if (!key_valid(key) || same_version(key->version, ring->active.version)) return BARE_INVALID;
        for (size_t j = 0; j < i; ++j)
            if (same_version(key->version, ring->previous[j].version)) return BARE_INVALID;
    }
    return BARE_OK;
}

static const bare_secret_key *find_key(const bare_secret_ring *ring, bare_str version)
{
    if (!version.len || same_version(version, ring->active.version)) return &ring->active;
    for (size_t i = 0; i < ring->previous_count; ++i)
        if (same_version(version, ring->previous[i].version)) return &ring->previous[i];
    return NULL;
}

bool bare_secret_has(const bare_secret_ring *ring, bare_str version)
{
    return bare_secret_version_valid(version) && bare_secret_check(ring) == BARE_OK && find_key(ring, version);
}

bare_status bare_secret_mac(const bare_secret_ring *ring, bare_str version, bare_str data,
                             unsigned char out[BARE_SECRET_MAC_LENGTH])
{
    if (!out) return BARE_INVALID;
    OPENSSL_cleanse(out, BARE_SECRET_MAC_LENGTH);
    if (bare_secret_check(ring) != BARE_OK || (version.len && !bare_secret_version_valid(version)) ||
        !data.data || data.len > 65536) return BARE_INVALID;
    const bare_secret_key *key = find_key(ring, version);
    if (!key) return BARE_NOT_FOUND;
    unsigned length = 0;
    if (HMAC(EVP_sha256(), key->material.data, (int)key->material.len,
             (const unsigned char *)data.data, data.len, out, &length) && length == BARE_SECRET_MAC_LENGTH)
        return BARE_OK;
    OPENSSL_cleanse(out, BARE_SECRET_MAC_LENGTH);
    return BARE_INTERNAL;
}
