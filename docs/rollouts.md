---
description: Release a feature to a stable workspace cohort, make temporary exceptions, and inspect who gets it.
---

# Rollout controls

The issue search feature looks up its workspace flag after membership has been checked. The flag selects an experience and the workspace policy still decides which records the actor can see.

```sh
./build/app flags set issue-search 2500
./build/app flags override issue-search demo on 1800
./build/app flags explain issue-search demo
./build/app flags cohort issue-search 25
./build/app audit demo flag.override-changed
```

2,500 basis points means each workspace whose stable bucket is below 2,500 sees search. Increasing the percentage keeps the earlier cohort. A temporary override wins until its expiry. New overrides default to one hour and accept an explicit duration from one second to seven days. `inherit` removes the override immediately. Existing permanent overrides survive upgrades and should be reviewed during rollout.

`flags explain` returns a JSON decision with its source, bucket and override expiry. `flags cohort` returns one JSON record per workspace in slug order. To continue, pass the last workspace as the next argument after the limit. Platform operators can click the flag target in the admin audit trail to see the current cohort. The audit event describes the change and the inspection shows the live decision.

For another feature, call `bare_rollout_evaluate(&rule, &decision)` with a stable feature ID, a stable subject ID and the caller's clock. The library returns the bucket and the decision source. Keep policy storage in the application and check access before evaluation. [Public API](../include/bare_rollout.h) · [Workspace controls](../starters/team/workspace_controls.c)
