---
description: Edit localized text and HTML email, preview the exact templates offline, and inspect the worker's private captures.
---

# Email templates and previews

Render a subject, plain-text body and optional HTML body from the same fields. Pass the resulting message to a capture inbox for local testing or the SMTP driver for delivery. In a generated project, keep each message under `mail_templates/` with a folder per locale.

| File | What goes in it |
| --- | --- |
| `subject.txt` | One line for the inbox subject |
| `text.txt` | A self-contained plain-text body with the links and instructions the reader needs |
| `body.html` | An optional HTML version of the same message |

## Add a message

Choose the locale in application code and save it on the job so a later worker can choose the same template. Give the message a default locale for missing translations. The view below is a `bare_mail_template` chosen for that locale. Use `{{customer_name}}` in the subject or body to insert its value.

```c
const bare_template_field fields[] = {
    {.name = "customer_name", .value = customer_name},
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

[Mail API](../include/bare_mail.h) · [Worker test and capture fixture](../tools/mail_smoke.py)

## Preview without sending

Render sample values and open the HTML in a browser. Use the same template and data to preview the plain body or write the full MIME message for a mail client. A preview with inert values can run offline. [Run a preview from the CLI](team-operations.md#preview-without-sending)

## Inspect a worker capture

Use the capture driver on a private directory to verify the message that a worker actually sent. For a retried job, give the capture a stable delivery ID. [Capture an example invitation](team-operations.md#inspect-a-worker-capture) · [SMTP settings](deployment.md#use-smtp-and-s3-in-a-generated-app)
