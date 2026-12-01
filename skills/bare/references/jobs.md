# Enqueue and inspect work

Use [issues.c](../../../starters/team/issues.c) for transactional enqueue and [worker.c](../../../starters/team/worker.c) for the capture-mail consumer. Pass the transaction used for the business write to `bare_job_enqueue`. Set a bounded payload, the message locale, an available time and an attempt ceiling. Jobs can execute again after lease expiry. Fence completions using the returned attempt and make the external side effect idempotent.

```sh
bare test
mkdir -m 700 mail
./build/app worker --once
./build/app jobs
```

The starter writes a capture file named by job ID. View it under `mail/`.
