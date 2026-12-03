---
description: Release a feature to a stable cohort and make temporary rollout exceptions.
---

# Rollout controls

Use a rollout to enable a feature for a stable percentage of users or workspaces. Check access first, then pass the verified subject ID to `bare_rollout_evaluate()`.

```c
const bare_rollout_rule rule = {
    .feature = BARE_STR("calendar-view"),
    .subject = workspace_slug,
    .configured = true,
    .basis_points = 2500,
    .now = now,
};
bare_rollout_decision decision;
bare_status status = bare_rollout_evaluate(&rule, &decision);
```

At 2,500 basis points, workspaces with buckets below 2,500 get the calendar view. After a successful evaluation, branch on `decision.enabled`. The same feature and workspace always produce the same bucket. Increasing the percentage keeps earlier workspaces enrolled.

Your application loads and stores its rules. Set `.default_enabled` to choose the fallback when a rule is unconfigured. Set `.override = BARE_ROLLOUT_ON` or `BARE_ROLLOUT_OFF` with an `.expires_at` in UTC seconds to make a temporary exception. The result includes `.source`, `.bucket` and `.override_expired` for diagnosis.

[Public API](../include/bare_rollout.h) · [Inspect a rollout in the team starter](team-operations.md#inspect-a-rollout)
