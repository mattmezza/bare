# Set up login and workspace authorization

Use [identity.c](../../../starters/team/identity.c) for broker identity handling, invite-only provisioning, sessions and memberships. The [deployment guide](../../../docs/deployment.md) gives Google-compatible broker and Caddy configuration. Google supplies a verified issuer and subject. Email is used as invitation contact data.

Pass a verified identity to the provisioning transaction. Keep membership and resource checks in the application service. Pass the typed actor, action and current workspace role into `issues_policy`. Check field-level rules before the mutation, within the same write transaction. The [test fixture](../../../starters/team/tests.c) demonstrates an owner, an invitee and a second workspace. Exercise both direct access and scoped lists.

Verify credential-free with `bare test`. Credentialed broker callbacks need the separate deployment lane.

The framework's [live service lane](../../../tools/services_smoke.py) verifies sign-in, invitation, fresh linking and re-sign-in using Dex. Follow the [deployment setup](../../../docs/deployment.md#verify-live-integrations) to exercise a provider and the private integration endpoints you will deploy.

## Roll out a workspace feature

Use `app flags set issue-search 2500` for a 25% stable cohort and `app flags override issue-search demo on 1800` for a 30-minute exception. Use `flags explain` for one workspace and `flags cohort` to review membership. The operator audit links to cohort inspection. Keep access checks in the service before evaluating the flag. See the [workspace policy and rollout implementation](../../../starters/team/workspace_controls.c) and verify with `bare test`.
