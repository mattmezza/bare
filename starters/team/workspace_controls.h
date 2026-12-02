#ifndef APP_WORKSPACE_CONTROLS_H
#define APP_WORKSPACE_CONTROLS_H

#include "app.h"
#include "bare_rollout.h"

/* Evaluate capacity inside the same writer transaction as the insert. */
bare_status app_quota_issue(bare_tx *, bare_str workspace);
bare_status app_quota_file(bare_tx *, bare_str workspace, int64_t bytes);

/* Call after the service has established workspace access. The caller chooses
 * the default for an unconfigured flag. Overrides win over stable rollouts. */
bare_status app_flag_enabled(bare_tx *, bare_str workspace, bare_str flag, int64_t now,
                             bool default_enabled, bool *enabled);
/* Each borrowed rule belongs to its callback. The caller authorizes inspection. */
typedef bare_status (*app_flag_observer)(const bare_rollout_rule *, void *);
bare_status app_flag_cohort(bare_tx *, bare_rollout_rule, bare_str after, size_t limit, app_flag_observer, void *);
/* Local operator interface. Called only for quotas and flags commands. */
bare_status app_workspace_controls(app_state *, int argc, char **argv);

#endif
