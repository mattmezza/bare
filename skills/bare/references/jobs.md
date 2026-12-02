# Enqueue and inspect work

Use [issues.c](../../../starters/team/issues.c) for transactional enqueue and [worker.c](../../../starters/team/worker.c) for the capture-mail consumer. Pass the transaction used for the business write to `bare_job_enqueue`. Set a bounded payload, the message locale, an available time and an attempt ceiling. Jobs can execute again after lease expiry. Fence completions using the returned attempt and make the external side effect idempotent.

```sh
bare test
mkdir -m 700 mail
./build/app worker --once
./build/app jobs
```

The starter writes a capture file named by job ID. View it under `mail/`.

Use `bare_webhook_enqueue` in the same transaction when a job delivers an integration event. Check the [outbox guide](../../../docs/storage.md#deliver-signed-webhooks-from-the-outbox) for the network profile, signing protocol and retry fixture. See the [workspace export and retention recipe](../../../docs/storage.md#export-workspace-data-and-expire-artifacts) for a bounded worker that streams an authorized snapshot and prunes expired records.
