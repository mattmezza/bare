#ifndef APP_WORKSPACE_CONTROLS_H
#define APP_WORKSPACE_CONTROLS_H

#include "app.h"

/* Evaluate capacity inside the same writer transaction as the insert. */
bare_status app_quota_issue(bare_tx *, bare_str workspace);
bare_status app_quota_file(bare_tx *, bare_str workspace, int64_t bytes);

/* Call after the service has established workspace access. The caller chooses
 * the default for an unconfigured flag. Overrides win over stable rollouts. */
bare_status app_flag_enabled(bare_tx *, bare_str workspace, bare_str flag,
                             bool default_enabled, bool *enabled);
/* Local operator interface. Called only for quotas and flags commands. */
bare_status app_workspace_controls(app_state *, int argc, char **argv);

#endif
