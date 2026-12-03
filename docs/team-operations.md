---
description: Run the team starter's queue, preview and capture email, configure rollout flags, and export workspace data.
---

# Run the starter’s data and jobs

These workflows use the app from the [team starter tour](team-starter.md). Commands that use the `acme` workspace assume you loaded the [demo database](team-starter.md#try-a-project-with-demo-data). For the C interfaces, see [SQLite](storage.md), [jobs](jobs.md), [email](email.md) and [rollout controls](rollouts.md).

## Run a job locally

Complete an [issue edit](issue-editor.md#send-an-edit) in the sample app. From the same project directory, inspect the queue, run one delivery attempt and inspect it again.

```sh
install -d -m 700 mail
./build/app jobs
BARE_MAIL_DIR="$PWD/mail" ./build/app worker --once
./build/app jobs
ls mail
```

Look for an `issue_changed` row with state `done` and a localized `.eml` capture in `mail/`. If more jobs were already waiting, rerun `worker --once` until the issue change runs. In a deployed service, run `./app worker` continuously under a supervisor. To preview or deliver invitations over SMTP, use the [email guide](email.md).

## Enable nightly retention

Enable nightly retention at 03:00 UTC and use the same private export directory on all workers. Run from the generated app with migrations applied.

```sh
install -d -m 700 exports
BARE_SCHEDULE_RETENTION=1 BARE_EXPORT_DIR="$PWD/exports" ./build/app worker
```

In another shell in the same app directory, run `./build/app schedule status` to see the cadence, next UTC epoch second, most recent queued slot, missed slots and overlap skips. The operator console's **Schedules** view shows those times in UTC.

## Configure the webhook destination

When delivery is configured, the example queues create, update and delete events for public issues. Payloads contain workspace and issue identifiers.

Build with `NETWORK=1` or use the network release. Configure `BARE_WEBHOOK_URL` and `BARE_WEBHOOK_SECRET` on both the server and worker. Use an operator-controlled HTTPS destination and a random 32–128 byte shared key. Set `BARE_WEBHOOK_CA` for a private CA. Keep the destination configured while the queue drains.

## Preview without sending

Run these commands inside a generated team app.

```sh
bare build
./build/app mail preview invitation de html > build/invitation-de.html
./build/app mail preview invitation de text
./build/app mail preview invitation de eml > build/invitation-de.eml
```

Open the HTML file in a browser for a quick layout check. Open the `.eml` in a mail client to check the subject and both body formats together. Use `en` for English or `issue_changed` to preview the issue notification. The command uses built-in sample input and an inert invitation code. It runs without a database, provider credentials, mail spool, or network access. Edit the source files and rebuild to refresh the preview. In `bare dev`, those edits rebuild the app and a failed preview check keeps the previous server running.

## Inspect a worker capture

Set `BARE_MAIL_DRIVER=capture` on the process that creates new invitations and on the worker. The example uses a fresh database in `build/` and an isolated inbox.

```sh
install -d -m 700 build/mail-inbox
export BARE_DB="$PWD/build/mail-demo.db"
export BARE_MAIL_DIR="$PWD/build/mail-inbox"
export BARE_MAIL_DRIVER=capture
export BARE_MAIL_FROM=sender@example.test
export BARE_ORIGIN=https://example.test
export BARE_INVITE_MAIL_KEY="$(openssl rand -hex 32)"
export BARE_LOCALE=de
./build/app migrate apply
./build/app bootstrap acme Acme https://issuer.example.test owner owner@example.test
./build/app invite acme invitee@example.test member >/dev/null
./build/app worker --once
ls build/mail-inbox
```

Open the resulting `job-*.eml` in a mail client. The worker stores captures with mode `0600` and leaves the first published message intact if the same job runs again. Keep the inbox private because real invitation captures contain a one-time code. The issue-change example writes to the private inbox using fixture-style addresses. Invitations use the configured sender and recipient and can go through the SMTP driver. [Configure provider SMTP](deployment.md#use-smtp-and-s3-in-a-generated-app)

## Search workspace issues

The starter builds SQLite with FTS5 and indexes issue titles. The migration rebuilds the index from existing issues and installs triggers for inserts, title edits, and deletes. The shared issue service filters by workspace, role, and issue visibility before it applies the cursor and page limit.

Enter a phrase in **Search issue titles**, or call `GET /api/workspaces/acme/issues?q=release+notes&limit=10` with a workspace bearer token. Search treats punctuation and words as literal phrase input. Slug ordering and the `after` cursor work with or without a search. [Query implementation](../starters/team/issues.c) · [SQLite FTS5](https://www.sqlite.org/fts5.html)

## Set workspace quotas and feature rollouts

```sh
./build/app quotas set acme 2000 1000 536870912
./build/app quotas show acme
./build/app flags set issue-search 2500
./build/app flags override issue-search acme on
./build/app flags check issue-search acme
./build/app flags override issue-search acme inherit
```

The quota arguments cap issue count, file count, and total stored file bytes. Use `unlimited` for any argument. The service checks usage on the writer connection before inserting and returns HTTP 409 when a limit would be crossed. Lowering a quota preserves existing records and prevents further growth. A separate filesystem quota can bound temporary upload spools.

Rollouts use basis points. `2500` enables a flag for approximately a quarter of workspaces. A workspace and flag always hash to the same bucket, so increasing the threshold keeps already enrolled workspaces enabled. Explicit on or off overrides take precedence. The starter enables issue search by default and checks it after membership. Your services can call `app_flag_enabled` with a flag key and an explicit default. Keep access policy checks independent of flags. [Starter services](../starters/team/workspace_controls.c)

## Inspect a rollout

```sh
./build/app flags set issue-search 2500
./build/app flags override issue-search demo on 1800
./build/app flags explain issue-search demo
./build/app flags cohort issue-search 25
./build/app audit demo flag.override-changed
```

2,500 basis points means each workspace whose stable bucket is below 2,500 sees search. Increasing the percentage keeps the earlier cohort. A temporary override wins until its expiry. New overrides default to one hour and accept an explicit duration from one second to seven days. `inherit` removes the override immediately. Existing permanent overrides survive upgrades and should be reviewed during rollout.

`flags explain` returns a JSON decision with its source, bucket and override expiry. `flags cohort` returns one JSON record per workspace in slug order. To continue, pass the last workspace as the next argument after the limit. Platform operators can click the flag target in the admin audit trail to see the current cohort. The audit event describes the change and the inspection shows the live decision.

## Export workspace data and expire artifacts

```sh
install -d -m 700 exports
export BARE_EXPORT_DIR="$PWD/exports"
id=$(./build/app export request acme 1)
./build/app worker
# In a second shell with the same database and BARE_EXPORT_DIR:
./build/app export status "$id" 1
(umask 077; ./build/app export read "$id" 1 > "$HOME/acme.ndjson")
```

Set `id` to the export ID printed by `export request` if you read it from another shell. The starter allows the current workspace owner to request and read an export using the local operator CLI. The worker checks ownership again before it publishes. Each NDJSON line contains an issue or file metadata from one SQLite snapshot. The export includes private issues visible to the owner, with a combined cap of 50,000 records and 16 MiB. Store archives and downloaded copies outside version control. The export contains no file contents or account credentials.

An export expires seven days after the request. Use the [recurring retention job](#enable-nightly-retention) or queue `./build/app retention enqueue` from your deployment timer. Keep the worker running with the same private export directory. The job removes expired archives, sessions, invitations, API tokens, and idempotency records in batches of 128, scheduling a continuation if any batch fills. Live issues, file contents, and job history are preserved. Files copied elsewhere and exported pre-change backups follow your storage policy. [CLI test](../tools/data_smoke.py)

## Configure actor limits

Apply migrations and set the following before starting the server.

```sh
export BARE_ACTOR_REQUESTS=120
export BARE_ACTOR_WINDOW=60
export BARE_ACTOR_SCOPE=account
./build/app migrate apply
./build/app serve
```

Scope `account` combines credentials for one account. Scope `credential` separates verified API tokens and uses account IDs for browser sessions. Scope `workspace` uses the validated API token scope or authorized browser workspace and falls back to the account on browser routes without a workspace. Public routes and the separate metrics credential bypass this policy.

Set `BARE_ACTOR_SHARED=1` for a SQLite-backed window shared by processes on one host. [Policy code](../starters/team/rate.c)

## Open the operator console

The team starter includes an opt-in console at `/admin`. Its overview shows workspace and user counts, job backlog and failures, current socket and queue pressure, and recent requests. The Requests and Jobs views can refresh in place. SQLite holds operator grants independently from workspace ownership.

![The operator console shows workspace, user and job totals above a table of recent request timings.](assets/operator-console.png)

Apply migrations, grant a specific existing user, then start the app with the console enabled.

```sh
./build/app migrate apply
./build/app admin grant 1
BARE_ADMIN=1 ./build/app serve
```

Sign in with that user's browser account and visit `/admin`. Revoke the grant with `./build/app admin revoke 1`. The next request reads the updated grant. API-only builds omit the templates and operator console commands.

Use the **Audit** page to filter committed account and workspace actions. The local CLI can filter the same records with `./app audit acme token.revoked`. [Audit and request timings](operations.md)

## Rotate invitation signing keys

Invitation delivery may happen after the request that queued it. The job stores a nonce, invitation digest, and key version. A worker combines the nonce with that version's material to reproduce the original code. Database rows and job status contain no key material.

The existing `BARE_INVITE_MAIL_KEY` setting remains the primary 64-hex secret. Its initial version defaults to `legacy`, including for jobs queued before versioning. While that version stays active, new jobs use the earlier job format so existing workers can process them during the upgrade. Pick a distinct nonsecret version for each new key. Change the environment through your service manager's secret store.

1. Keep the old key active and stage the new version using `BARE_INVITE_MAIL_PREVIOUS_VERSION` and `BARE_INVITE_MAIL_PREVIOUS_KEY` on every invitation producer and worker. Restart so all processes can open both versions.
2. Switch `BARE_INVITE_MAIL_KEY_VERSION` and `BARE_INVITE_MAIL_KEY` to the new pair. Move the original version and key to the previous slot. Restart producers and workers with the overlapping configuration.
3. Run `./build/app secrets status` against the service database. Each JSON line reports a version, active status, availability and the number of pending, leased or failed jobs that could still send an unexpired invitation. The command fails if one of those jobs needs unavailable material.
4. Once all producers use the new version and the old count reaches zero, remove the previous pair and restart. Already delivered invitation codes remain valid until redeemed or expired.

A rotation changes material used by new invitation jobs. SMTP, S3, broker and external webhook credentials have separate provider-specific rotation procedures.
