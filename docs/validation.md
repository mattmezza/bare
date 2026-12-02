---
description: Learn how a JSON contract becomes a typed C binder, field-level 422 errors, and OpenAPI documentation.
---

# Validate input with contracts

An input contract says what a caller can send. The team starter's issue edit takes its IDs from the URL, requires a title and accepts an optional privacy setting. Declare those fields in `contracts.json` and call the generated binder to get a typed C record or field errors.

<ol class="flow" aria-label="Contract workflow">
  <li><strong>Declare</strong><span>Give each field a name, source, type and rules in contracts.json.</span></li>
  <li><strong>Build</strong><span>The generator emits a C struct, validation rules and a binder.</span></li>
  <li><strong>Bind</strong><span>One function call fills the record or reports where the request failed.</span></li>
</ol>

## Declare a contract

This is the JSON edit contract from the starter. The browser form uses its own input contract for editable fields and the loaded revision. The [session write check](sessions.md#protect-a-browser-write) handles the CSRF token before the binder runs.

```json
{
  "issue_update_json": {
    "kind": "input",
    "fields": {
      "workspace_id": {"type": "text", "max": 40, "format": "slug", "source": "path"},
      "issue_id": {"type": "text", "max": 40, "format": "slug", "source": "path"},
      "title": {"type": "text", "min": 1, "max": 80, "nonblank": true},
      "private": {"type": "bool", "required": false}
    }
  }
}
```

Run `bare check` in the app. Generation produces `build/contracts.gen.h` and `build/contracts.gen.c`. The route references `issue_update_json_spec`, which is also what OpenAPI reads. Define a separate output contract for the fields that may be returned to a client.

| Rule | Applies to | Meaning |
| --- | --- | --- |
| `required` | All fields | Defaults to true. Optional members get a `has_<field>` flag. Path fields are required. |
| `source` | All fields | Choose `path`, `query`, or `body` for input. The default is `body`. Output fields default to `output`. |
| `min`, `max` | `text` | UTF-8 byte lengths. The minimum defaults to 0 and the maximum is required. |
| `nonblank` | `text` | Requires a byte other than ASCII space, tab, or line whitespace. |
| `format` | `text` | `slug` begins with a lowercase ASCII letter or digit and allows hyphens after the first character. `email` checks for visible ASCII with one interior `@`. Verify possession through your identity or mail workflow. |
| `choices` | `text` | Accepts 1–32 declared strings using exact, case-sensitive equality. |
| `min`, `max` | `i64` | Inclusive signed 64-bit bounds, each optional. |

An API route with a structured body accepts a flat JSON object. Browser inputs can use a URL-encoded form. Both can declare query and path fields. JSON booleans take `true` and `false`. Query and form booleans also accept `1` and `0`. Omit an optional field to leave its presence flag clear. `null` fails scalar binding.

## Bind and return field errors

Use the generated `<contract>_bind()` for handlers that return a generic input error, or `<contract>_bind_checked()` when callers need field feedback.

```c
issue_update_json input;
bare_validation errors;
bare_status status = issue_update_json_bind_checked(request, &input, &errors);
if (status == BARE_BAD_INPUT) {
    return bare_validation_error(request, &errors);
}
if (status != BARE_OK) {
    return bare_error(request, status);
}
/* Pass the validated record to the application service. */
```

| Caller sends | Result |
| --- | --- |
| `{"title":"New title"}` | `has_private == false`. The service leaves privacy unchanged. |
| `{"title":"New title","private":false}` | `has_private == true` and `private == false`. The service checks whether the caller may change privacy. |
| `{"title":"   ","private":0}` | HTTP 422 with `blank` for the title and `type` for privacy. |
| `{"title":"New title","author_id":12}` | HTTP 422 with `unknown` for the extra field. |

The title and boolean errors can appear together in one reply.

```json
{
  "error": {
    "status": 422,
    "fields": [
      {"field": "title", "source": "body", "code": "blank"},
      {"field": "private", "source": "body", "code": "type"}
    ],
    "truncated": false
  }
}
```

The report holds up to 32 entries. An unknown input name or a source-wide syntax error omits `field`. Reports contain declared names and stable codes. Keep submitted passwords, tokens and other payload values out of messages. In HTML, map a field and code to localized text and re-render the form or its htmx fragment. [Try the issue edit over JSON and HTML](issue-editor.md)

## Validate native calls and business rules

Use the generated `<contract>_validate(&input, &errors)` when a native host or internal caller constructs the input itself. Set presence flags explicitly for optional values. A successful binder also provides typed views that borrow the HTTP request. Copy values you retain beyond it. The model validator reads caller-owned data and borrows declaration names in reports.

After binding, the app still decides whether this user can make this change. The issue service reads membership and issue state inside the write transaction. Keep cross-field and domain checks in the service too. Start with a zero-initialized report when you only need service errors, and append an error with `bare_validation_add()` using a known field name and `BARE_FIELD_INVALID`. Keep required database invariants in SQLite as well.

Inspect the schema with `./build/app openapi`. It includes integer bounds, string choices, formats, and the `x-min-bytes`, `x-max-bytes` and `x-nonblank` extensions. Run `bare check`, `bare test` and `bare test --profile api` from the generated app. [Declarations](../starters/team/contracts.json) · [Handlers](../starters/team/api.c) · [Public API](../include/bare_contract.h)
