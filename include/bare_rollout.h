#ifndef BARE_ROLLOUT_H
#define BARE_ROLLOUT_H
#include "bare.h"

typedef enum { BARE_ROLLOUT_INHERIT, BARE_ROLLOUT_ON, BARE_ROLLOUT_OFF } bare_rollout_override;
typedef enum { BARE_ROLLOUT_DEFAULT, BARE_ROLLOUT_COHORT, BARE_ROLLOUT_OVERRIDE } bare_rollout_source;
typedef struct {
    bare_str feature, subject; /* Stable IDs, 1–64 and 1–128 bytes, without '/'. */
    bool configured;           /* False selects the default for this feature. */
    bool default_enabled;
    unsigned basis_points;    /* 0 through 10000. */
    bare_rollout_override override;
    int64_t expires_at;        /* UTC seconds. Zero selects a permanent override. */
    int64_t now;               /* UTC seconds supplied by the app. */
} bare_rollout_rule;
typedef struct {
    unsigned bucket;          /* Stable for this feature and subject, 0–9999. */
    bool enabled, override_expired;
    bare_rollout_source source;
} bare_rollout_decision;

/* Pure decision, with no allocation, storage or authorization. Inputs live
 * through the call. Increasing basis points keeps the earlier cohort. */
bare_status bare_rollout_evaluate(const bare_rollout_rule *, bare_rollout_decision *);
const char *bare_rollout_source_name(bare_rollout_source);

#endif
