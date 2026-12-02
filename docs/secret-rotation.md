---
description: Rotate invitation signing material with overlapping versions and inspect pending delivery safely.
---

# Rotate invitation secrets

Invitation delivery may happen after the request that queued it. The job stores a nonce, invitation digest, and key version. A worker combines the nonce with that version's material to reproduce the original code. Database rows and job status contain no key material.

The existing `BARE_INVITE_MAIL_KEY` setting remains the primary 64-hex secret. Its initial version defaults to `legacy`, including for jobs queued before versioning. While that version stays active, new jobs use the earlier job format so existing workers can process them during the upgrade. Pick a distinct nonsecret version for each new key. Change the environment through your service manager's secret store.

1. Keep the old key active and stage the new version using `BARE_INVITE_MAIL_PREVIOUS_VERSION` and `BARE_INVITE_MAIL_PREVIOUS_KEY` on every invitation producer and worker. Restart so all processes can open both versions.
2. Switch `BARE_INVITE_MAIL_KEY_VERSION` and `BARE_INVITE_MAIL_KEY` to the new pair. Move the original version and key to the previous slot. Restart producers and workers with the overlapping configuration.
3. Run `./build/app secrets status` against the service database. Each JSON line reports a version, active status, availability and the number of pending, leased or failed jobs that could still send an unexpired invitation. The command fails if one of those jobs needs unavailable material.
4. Once all producers use the new version and the old count reaches zero, remove the previous pair and restart. Already delivered invitation codes remain valid until redeemed or expired.

A rotation changes material used by new invitation jobs. SMTP, S3, broker and external webhook credentials have separate provider-specific rotation procedures.

For other apps, validate an immutable `bare_secret_ring` once at startup. Persist the active version with the work and use `bare_secret_mac()` with that exact version when you resume. The app owns the key storage and its lifetime. Use a dedicated ring per purpose. [Public API](../include/bare_secrets.h) · [Worker flow](../starters/team/invite_mail.c) · [Rotation and upgrade fixture](../tools/mail_smoke.py)
