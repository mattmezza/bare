#include "bare_rollout.h"

#include <openssl/evp.h>
#include <string.h>

static bool identifier(bare_str value, size_t maximum)
{
    return value.data && value.len && value.len <= maximum &&
        !memchr(value.data, '/', value.len) && !memchr(value.data, 0, value.len);
}

bare_status bare_rollout_evaluate(const bare_rollout_rule *rule, bare_rollout_decision *decision)
{
    if (!decision || !rule || !identifier(rule->feature, 64) || !identifier(rule->subject, 128) ||
        rule->basis_points > 10000 || rule->now < 0 || rule->expires_at < 0 ||
        (unsigned)rule->override > BARE_ROLLOUT_OFF) return BARE_INVALID;
    char key[193];
    memcpy(key, rule->feature.data, rule->feature.len);
    key[rule->feature.len] = '/';
    memcpy(key + rule->feature.len + 1, rule->subject.data, rule->subject.len);
    unsigned char hash[32];
    size_t size;
    if (EVP_Q_digest(NULL, "SHA256", NULL, key, rule->feature.len + 1 + rule->subject.len, hash, &size) != 1 ||
        size != sizeof(hash)) return BARE_INTERNAL;
    uint32_t value = ((uint32_t)hash[0] << 24) | ((uint32_t)hash[1] << 16) |
                     ((uint32_t)hash[2] << 8) | hash[3];
    *decision = (bare_rollout_decision){.bucket = (unsigned)((uint64_t)value * 10000 >> 32),
        .source = rule->configured ? BARE_ROLLOUT_COHORT : BARE_ROLLOUT_DEFAULT};
    decision->enabled = rule->configured ? decision->bucket < rule->basis_points : rule->default_enabled;
    if (rule->configured && rule->override != BARE_ROLLOUT_INHERIT) {
        decision->override_expired = rule->expires_at != 0 && rule->expires_at <= rule->now;
        if (!decision->override_expired) {
            decision->source = BARE_ROLLOUT_OVERRIDE;
            decision->enabled = rule->override == BARE_ROLLOUT_ON;
        }
    }
    return BARE_OK;
}

const char *bare_rollout_source_name(bare_rollout_source source)
{
    switch (source) {
    case BARE_ROLLOUT_DEFAULT: return "default";
    case BARE_ROLLOUT_COHORT: return "cohort";
    case BARE_ROLLOUT_OVERRIDE: return "override";
    }
    return "unknown";
}
