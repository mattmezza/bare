---
description: Learn how a JSON contract becomes a typed C binder, field-level 422 errors, and OpenAPI documentation.
---

# Validate input with contracts

An input contract says what a caller can send. For a room settings endpoint, take the room ID from the URL, require a name and accept an optional booking setting. Declare those fields in `contracts.json` and call the generated binder to get a typed C record or field errors.

<ol class="flow" aria-label="Contract workflow">
  <li><strong>Declare</strong><span>Give each field a name, source, type and rules in contracts.json.</span></li>
  <li><strong>Build</strong><span>The generator emits a C struct, validation rules and a binder.</span></li>
  <li><strong>Bind</strong><span>One function call fills the record or reports where the request failed.</span></li>
</ol>

## Bind and return field errors

In your handler, call the generated binder once. On success, `input` has the checked path and body fields. On invalid input the same call provides field names and error codes for the response.

```c
room_update input;
bare_validation errors;
bare_status status = room_update_bind_checked(request, &input, &errors);
if (status == BARE_BAD_INPUT) {
    return bare_validation_error(request, &errors);
}
if (status != BARE_OK) {
    return bare_error(request, status);
}
/* Pass the validated record to the application service. */
```

## Declare a contract

Add this declaration to your project's `contracts.json`, alongside any other contracts. The `room_update` name becomes the prefix for the generated C API. Give a browser form its own contract if its editable fields differ. The [session write check](sessions.md#protect-a-browser-write) handles the CSRF token before the binder runs.

```json
{
  "room_update": {
    "kind": "input",
    "fields": {
      "room_id": {"type": "text", "max": 40, "format": "slug", "source": "path"},
      "name": {"type": "text", "min": 1, "max": 80, "nonblank": true},
      "bookable": {"type": "bool", "required": false}
    }
  }
}
```

Run `bare check` in the app. Generation produces `build/contracts.gen.h` and `build/contracts.gen.c`. The route references `room_update_spec`, which is also what OpenAPI reads. Define a separate output contract for the fields that may be returned to a client.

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

## Read the validation result

| Caller sends | Result |
| --- | --- |
| `{"name":"Quiet room"}` | `has_bookable == false`. The service leaves the booking setting unchanged. |
| `{"name":"Quiet room","bookable":false}` | `has_bookable == true` and `bookable == false`. The service checks whether the caller may change the booking setting. |
| `{"name":"   ","bookable":0}` | HTTP 422 with `blank` for the name and `type` for the booking setting. |
| `{"name":"Quiet room","owner_id":12}` | HTTP 422 with `unknown` for the extra field. |

The name and boolean errors can appear together in one reply.

```json
{
  "error": {
    "status": 422,
    "fields": [
      {"field": "name", "source": "body", "code": "blank"},
      {"field": "bookable", "source": "body", "code": "type"}
    ],
    "truncated": false
  }
}
```

Use the generated `<contract>_bind()` when a status is enough and your caller needs no field report. A checked report holds up to 32 entries. An unknown input name or a source-wide syntax error omits `field`. Reports contain declared names and stable codes. Keep submitted passwords, tokens and other payload values out of messages. In HTML, map a field and code to localized text and re-render the form or its htmx fragment.

## Validate native calls and business rules

Use the generated `<contract>_validate(&input, &errors)` when a native host or internal caller constructs the input itself. Set presence flags explicitly for optional values. A successful binder also provides typed views that borrow the HTTP request. Copy values you retain beyond it. The model validator reads caller-owned data and borrows declaration names in reports.

After binding, the app still decides whether this user can make this change. For example, a service can check current membership and whether the room is locked inside the write transaction. Keep cross-field and domain checks in the service too. Start with a zero-initialized report when you only need service errors, and append an error with `bare_validation_add()` using a known field name and `BARE_FIELD_INVALID`. Keep required database invariants in SQLite as well.

Inspect the schema with `./build/app openapi`. It includes integer bounds, string choices, formats, and the `x-min-bytes`, `x-max-bytes` and `x-nonblank` extensions. Run `bare check`, `bare test` and `bare test --profile api` from the generated app. [Route declaration](http.md#inspect-a-json-endpoint) · [Public API](../include/bare_contract.h)
