---
description: Edit localized text and HTML email, preview the exact templates offline, and inspect the worker's private captures.
---

# Email templates and previews

The team starter puts invitation and issue-change email in `mail_templates/`. Each message has a folder per locale with three editable UTF-8 files.

| File | What goes in it |
| --- | --- |
| `subject.txt` | One line for the inbox subject |
| `text.txt` | A self-contained plain-text body with the links and instructions the reader needs |
| `body.html` | An optional HTML version of the same message |

For example, edit `mail_templates/invitation/de/body.html` to change the German invitation layout. Edit `text.txt` in that folder when the instructions change. Use `{{workspace}}`, `{{origin}}`, and `{{code}}` to insert values supplied by the invitation worker.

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

## Add a message

Give the message an English template as its fallback. Add other locales as sibling folders and choose the locale in application code. The invitation and issue-change jobs save their chosen locale at enqueue time, so a worker default change leaves already queued messages in their original language. A starter worker falls back to English for an unknown or empty job locale. The preview command requires an exact locale so it catches typos.

Define the fields when rendering. For example, the issue job passes its stored workspace and issue identifier as `issue`. Add a fixture to `render_sample()` for new messages you want to preview with the CLI. `bare check` renders each template backed by a fixture and identifies the locale folder when a render fails. Template files are embedded during the app build, including in the static and API-only profiles.

```c
const bare_template_field fields[] = {
    {.name = "issue", .value = issue_identifier},
};
bare_mail_content content;
bare_status status = bare_mail_render(view, fields, 1, &content);
if (status != BARE_OK) return status;

const bare_mail mail = {
    .from = sender,
    .to = recipient,
    .subject = content.subject,
    .body = content.text,
    .html = content.html,
};
status = bare_mail_send(driver, NULL, &mail);
bare_mail_content_destroy(&content);
return status;
```

The renderer substitutes text directly into the subject and plain body and escapes it in HTML text and quoted attributes. Unknown fields and raw markup fail rendering. Build links from an application-validated origin and known paths. Render and deliver on the worker after the business transaction has committed. Capture and SMTP share the same MIME writer. Message bodies have a combined 64 KiB limit and subjects have a 240-byte limit.

[Mail API](../include/bare_mail.h) · [Starter renderer and fixture models](../starters/team/mail_templates.c) · [Worker test and capture fixture](../tools/mail_smoke.py)
