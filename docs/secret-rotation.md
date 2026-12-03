---
description: Rotate signing material without stranding queued work that still needs an older key.
---

# Rotate signing secrets

Give each signing key a version. When work will run later, keep the version with the job so the worker can use the same key after a rotation. Load the active and overlapping keys into a `bare_secret_ring` at startup and validate it with `bare_secret_check()`.

```c
unsigned char mac[BARE_SECRET_MAC_LENGTH];
bare_status status = bare_secret_mac(ring, saved_version, message, mac);
```

The call uses the version the job saved. For new work use `ring->active.version`. Unknown versions return `BARE_NOT_FOUND` and leave the output zeroed. Use a different ring per signing purpose, keep the configuration immutable and treat the bytes as service secrets. Store only the version in the job.

Stage the new key on every producer and worker, switch the active version, then let work using the old version drain before removing that key. Review terminal failures that might be retried before declaring a rotation complete.

[Public API](../include/bare_secrets.h) · [Rotate the starter's invitation keys](team-operations.md#rotate-invitation-signing-keys)
