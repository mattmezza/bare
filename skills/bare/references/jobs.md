# Enqueue and inspect work

Use [issues.c](../../../starters/team/issues.c) for transactional enqueue and [worker.c](../../../starters/team/worker.c) for the capture-mail consumer. Pass the transaction used for the business write to `bare_job_enqueue`. Set a bounded payload, the message locale, an available time and an attempt ceiling. Jobs can execute again after lease expiry. Fence completions using the returned attempt and make the external side effect idempotent.

```sh
bare test
mkdir -m 700 mail
./build/app worker --once
./build/app jobs
```

The starter writes a private `.eml` capture named by job ID. Open it in a mail client. Edit [mail templates](../../../starters/team/mail_templates/) for the subject, plain text and HTML, then rebuild and preview with inert sample data.

```sh
bare build
./build/app mail preview invitation de html > build/invitation-de.html
./build/app mail preview invitation de text
./build/app mail preview invitation de eml > build/invitation-de.eml
```

Use the [email guide](../../../docs/email.md) and [starter renderer](../../../starters/team/mail_templates.c) for field binding and SMTP delivery. Verify both formats and worker capture with `python3 tools/mail_smoke.py build/team/app` from the framework checkout after building the team app there.

Use `bare_webhook_enqueue` in the same transaction when a job delivers an integration event. Check the [outbox guide](../../../docs/storage.md#deliver-signed-webhooks-from-the-outbox) for the network profile, signing protocol and retry fixture. See the [workspace export and retention recipe](../../../docs/storage.md#export-workspace-data-and-expire-artifacts) for a bounded worker that streams an authorized snapshot and prunes expired records.

For recurring retention, use `.overlap = BARE_SCHEDULE_COALESCE` to skip due slots while an earlier occurrence is queued or leased. Apply migration `0018_schedule_overlap` and consult `./build/app schedule status` for the skip count. Verify with `python3 tools/operations_smoke.py starters/team/build/app` after `make -C starters/team test`. [Starter schedule](../../../starters/team/schedules.c) · [Coalescing guide](../../../docs/jobs.md#keep-one-occurrence-active)

To run jobs inside the server process, start `bare_workers_start()` with a kind-to-handler table, up to eight job threads and periodic tasks that each get their own thread. Call `bare_workers_stop()` before `bare_server_stop()` and retry on `BARE_DEADLINE`. Handlers return `BARE_OK` to acknowledge and anything else to retry. Long tasks check `bare_workers_stopping()`. [Worker guide](../../../docs/jobs.md#run-workers-in-the-server-process)

## Rotate invitation delivery keys

Set `BARE_INVITE_MAIL_KEY_VERSION` with the new active material and keep the old version and material in `BARE_INVITE_MAIL_PREVIOUS_VERSION` and `BARE_INVITE_MAIL_PREVIOUS_KEY`. Stage both versions on all processes before switching the active version. Check `./build/app secrets status` and retire the old key once it has no live jobs. Verify both versions and the old job format with the [mail smoke test](../../../tools/mail_smoke.py) using `python3 tools/mail_smoke.py build/team/app` from the framework checkout.
