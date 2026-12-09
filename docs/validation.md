---
description: Learn how a JSON contract becomes a typed C binder for JSON bodies, forms and queries, with field-level 422 errors and OpenAPI documentation.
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
| `check` | `text`, `i64` | Names an app C function that accepts or rejects the value. See [Add an app check](#add-an-app-check). |
| `nullable` | Body and output fields | Accepts JSON `null` and sets a `<field>_null` flag. See [Tell null from a missing field](#tell-null-from-a-missing-field). |
| `items`, `max_items`, `min_items` | `array` | Declares each item and the item count. See [Accept lists and nested objects](#accept-lists-and-nested-objects). |
| `fields`, `unknown` | `object` | Declares the nested fields and whether to ignore undeclared ones. |

An API route takes a JSON object body. Browser routes and [machine routes](#bind-a-form-post-from-another-service) also accept a URL-encoded form. All of them can declare query and path fields. JSON booleans take `true` and `false`. Query and form booleans also accept `1` and `0`. Omit an optional field to leave its presence flag clear. `null` fails binding unless the field is nullable.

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

## Accept lists and nested objects

A request can carry a list and a group of related values. This contract pins several messages in a channel and optionally notifies people:

```json
{
  "message_pin": {
    "kind": "input",
    "fields": {
      "channel_id": {"type": "i64", "source": "path", "min": 1},
      "message_ids": {"type": "array", "min_items": 1, "max_items": 50, "items": {"type": "i64", "min": 1}},
      "notify": {"type": "object", "required": false, "fields": {
        "mode": {"type": "text", "max": 8, "choices": ["channel", "author"]},
        "note": {"type": "text", "max": 200, "required": false}
      }}
    }
  }
}
```

A caller sends `{"message_ids":[41,42],"notify":{"mode":"channel"}}`. The generator names a nested struct after the contract and field:

```c
typedef struct {
    bare_str mode;
    bare_str note;
    bool has_note;
} message_pin_notify;

typedef struct {
    int64_t channel_id;
    bare_i64_list message_ids;
    message_pin_notify notify;
    bool has_notify;
} message_pin;
```

Read the list through `items` and `count`. Items live in request memory, like text views:

```c
for (size_t i = 0; i < input.message_ids.count; ++i) {
    status = pin_message(service, input.channel_id, input.message_ids.items[i]);
}
if (input.has_notify) {
    notify_pin(service, input.notify.mode, input.notify.has_note ? input.notify.note : (bare_str){0});
}
```

Text, integer and boolean items use `bare_text_list`, `bare_i64_list` and `bare_bool_list`. Items can also be objects declared with `"items": {"type": "object", "fields": {...}}`. Then the generator emits `<contract>_<field>_item` and a `<contract>_<field>_list` with the same `items` and `count` members. An array of arrays is not supported.

| Rule | Meaning |
| --- | --- |
| `max_items` | Required, from 1 to 1000. More items report `too_long`. |
| `min_items` | Optional, defaults to 0. Fewer items report `too_short`. |
| `items` | The item type and its rules. Text items need `max` and accept `min`, `nonblank`, `format`, `choices` and `check`. Integer items accept `min`, `max` and `check`. |
| `fields` | The fields of an object or object item. Nested fields take `type`, `required`, `nullable` and their type's rules, but no `source`. |
| `unknown` | `"reject"` or `"ignore"` for undeclared names in this object. Nested objects inherit the policy of the object that contains them. |

Errors inside a nested object name the path, such as `notify.mode`. Errors in object items use `[]` without an index, such as `attachments[].title`. An array reports its first invalid item only. An undeclared name inside an object reports `unknown` with the object's name. A duplicate name inside an object reports `duplicate`, as at the top level.

Objects and arrays nest at most 8 levels, counting the body object and each array. A strict contract treats JSON nested deeper than it declares as `malformed`, even in undeclared fields. When any object in the contract ignores unknown names, undeclared values can nest up to 16 levels. JSON and form bodies are limited by the server's `max_body`, 64 KiB by default and at most 1 MiB. Array items in one request can use up to 1 MiB of request memory.

Query strings and forms bind arrays of text, integers or booleans from repeated names, such as `?ids=3&ids=9`. Objects and arrays of objects only bind from JSON; a form or query value for one reports `type`.

## Bind a form post from another service

Chat tools and payment providers often post URL-encoded forms with more fields than your handler needs. Declare only the fields you use and add `"unknown": "ignore"` to the contract:

```json
{
  "slash_command": {
    "kind": "input",
    "unknown": "ignore",
    "fields": {
      "command": {"type": "text", "min": 2, "max": 32},
      "text": {"type": "text", "max": 4000},
      "channel_id": {"type": "text", "max": 32},
      "user_id": {"type": "text", "max": 32},
      "response_url": {"type": "text", "max": 500, "required": false}
    }
  }
}
```

Mark the route as a machine route. Without `Origin` or `Cookie` headers, it accepts a cross-site write, including a form body. Authenticate the caller in the guard, for example with a shared signing secret.

```c
{.method = BARE_POST, .path = "/hooks/commands", .access = BARE_API_TOKEN, .api = true, .machine = true,
 .input = &slash_command_spec, .output = &command_reply_spec, .handler = run_command},
```

This post binds `command`, `text`, `channel_id` and `user_id` and skips `token`, `team_id` and `trigger_id`:

```sh
curl -X POST http://127.0.0.1:8080/hooks/commands -H "Authorization: Bearer $token" \
  -d 'token=x&team_id=T1&channel_id=C1&user_id=U1&command=%2Fweather&text=94070&trigger_id=1.2'
```

The same route also accepts a JSON body. OpenAPI lists both media types for machine routes whose body has no objects. An ignore policy applies to query names as well. A field that the contract declares is still checked, and a repeated name is still a `duplicate` unless the field is an array.

## Tell null from a missing field

Add `"nullable": true` to a body or output field when `null` means something different from leaving the field out. With an optional nullable field, a partial update can keep, clear or set a value:

```json
"topic": {"type": "text", "max": 80, "required": false, "nullable": true}
```

| Caller sends | Generated members |
| --- | --- |
| No `topic` | `has_topic == false` |
| `"topic": null` | `has_topic == true`, `topic_null == true`, and `topic` is empty |
| `"topic": "Launch"` | `has_topic == true`, `topic_null == false` |

A required nullable field must be present but can be `null`. Nullable works on text, integers, booleans, objects and arrays, but not on array items. It only applies to JSON; query and form values are never null. For an output contract, set `topic_null` to write `"topic": null`. OpenAPI writes the type as `["string", "null"]`.

## Add an app check

Use `check` for a rule the declaration cannot express, such as a known time zone. Name a C function and define it in your app:

```json
"timezone": {"type": "text", "max": 64, "check": "valid_timezone"}
```

```c
bool valid_timezone(bare_str value)
{
    return timezone_lookup(value) != NULL;
}
```

The generated header declares `bool valid_timezone(bare_str value);`. An `i64` field uses `bool name(int64_t value)`. The check runs after the declared rules and reports `invalid` when it returns false. A check on array items runs for each item. It runs on the thread that binds, validates or encodes the value. Keep it pure, fast and thread-safe, and do not read the database or call other services from it. Use the service for checks that need application state.

## Validate native calls and business rules

Use the generated `<contract>_validate(&input, &errors)` when a native host or internal caller constructs the input itself. Set presence flags explicitly for optional values. A successful binder also provides typed views that borrow the HTTP request. Copy values you retain beyond it. The model validator reads caller-owned data and borrows declaration names in reports.

After binding, the app still decides whether this user can make this change. For example, a service can check current membership and whether the room is locked inside the write transaction. Keep cross-field and domain checks in the service too. Start with a zero-initialized report when you only need service errors, and append an error with `bare_validation_add()` using a known field name and `BARE_FIELD_INVALID`. Keep required database invariants in SQLite as well.

Inspect the schema with `./build/app openapi`. It includes integer bounds, string choices, formats, array item counts, nested objects, nullable types, and the `x-min-bytes`, `x-max-bytes` and `x-nonblank` extensions. App checks are not described. Run `bare check`, `bare test` and `bare test --profile api` from the generated app. [Route declaration](http.md#inspect-a-json-endpoint) · [Public API](../include/bare_contract.h)
