---
description: Learn how a JSON contract becomes a typed C binder, field-level 422 errors, and OpenAPI documentation.
---

# Validate input with contracts

An input contract is the list of things a caller may send and the rules each value has to satisfy. For an issue edit, think “take the workspace and issue ID from the URL, require a title of 1–80 bytes that contains visible text, and optionally accept a true or false privacy setting.” Write those rules in `contracts.json`. Your C handler then asks for a clean, typed record and can read each member directly.

<ol class="flow" aria-label="Contract workflow">
  <li><strong>Declare</strong><span>Give each field a name, source, type and rules in contracts.json.</span></li>
  <li><strong>Build</strong><span>The generator emits a C struct, validation rules and a binder.</span></li>
  <li><strong>Bind</strong><span>One function call fills the record or reports where the request failed.</span></li>
</ol>

The generated files are `build/contracts.gen.h` and `build/contracts.gen.c`. The route references `issue_update_json_spec` and the handler calls `issue_update_json_bind_checked()`. OpenAPI uses the input metadata from the registered route. A separate output contract lists the fields the response may contain.

| Caller sends | What the handler gets or returns |
| --- | --- |
| `{"title":"New title"}` | A typed record with `has_private == false`. Leave privacy unchanged. |
| `{"title":"New title","private":false}` | A typed record with `has_private == true` and `private == false`. The service decides if the actor can change privacy. |
| `{"title":"   ","private":0}` | A 422 response identifying `title` as `blank` and `private` as the wrong `type`. |
| `{"title":"New title","author_id":12}` | A 422 response with an `unknown` field error. The input contract has no author field. |

After binding succeeds, the app still has to answer “may **this user** make **this change**?” The issue service loads current membership and issue data inside the transaction, applies the policy and makes the write only if allowed. The [issue editor walkthrough](issue-editor.md) follows both paths.

## Declare a contract

This is the JSON edit contract from the starter. The same browser form collects a CSRF token through its own input contract.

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

| Rule | Applies to | Meaning |
| --- | --- | --- |
| `required` | All fields | Defaults to true. Optional members get a `has_<field>` flag. Path fields are required. |
| `source` | All fields | Choose `path`, `query`, or `body` for input. The default is `body`. Output fields default to `output`. |
| `min`, `max` | `text` | UTF-8 byte lengths. The minimum defaults to 0 and the maximum is required. |
| `nonblank` | `text` | Requires a byte other than ASCII space, tab, or line whitespace. |
| `format` | `text` | `slug` begins with a lowercase ASCII letter or digit and allows hyphens after the first character. `email` checks for visible ASCII with one interior `@`. Verify possession through your identity or mail workflow. |
| `choices` | `text` | Accepts 1–32 declared strings using exact, case-sensitive equality. |
| `min`, `max` | `i64` | Inclusive signed 64-bit bounds, each optional. |

The source determines where bare looks for the field. Leaving `source` out means the body. The accepted representations are a flat JSON object, URL-encoded form, query string or matching path segments. An API route with a structured body accepts JSON. JSON booleans are `true` and `false`. Textual query and form booleans also accept `1` and `0`. Optional means the field may be omitted. `null` fails scalar binding. A supplied `false` sets the presence flag.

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

For example, a title made entirely of spaces and a numeric JSON boolean yield HTTP 422.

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

The report holds up to 32 entries. An unknown input name or a source-wide syntax error omits `field`. Reports contain declared names and stable codes. Keep submitted passwords, tokens and other payload values out of messages. In HTML, map a field and code to localized text and re-render the form or its htmx fragment.

## Validate native calls and business rules

Use the generated `<contract>_validate(&input, &errors)` when a native host or internal caller constructs the input itself. Set presence flags explicitly for optional values. A successful binder also provides typed views that borrow the HTTP request. Copy values you retain beyond it. The model validator reads caller-owned data and borrows declaration names in reports.

Range, format and choice rules describe a single field. Keep cross-field or domain checks with the service. Start with a zero-initialized report when you only need service errors, and append an error with `bare_validation_add()` using a known field name and `BARE_FIELD_INVALID`. Perform permission and state checks against current data in the resource transaction. Keep a required database invariant in SQLite as well.

Inspect the schema with `./build/app openapi`. It includes integer bounds, string choices, formats, and the `x-min-bytes`, `x-max-bytes` and `x-nonblank` extensions. Run `bare check`, `bare test` and `bare test --profile api` from the generated app. [Declarations](../starters/team/contracts.json) · [Handlers](../starters/team/api.c) · [Public API](../include/bare_contract.h)
