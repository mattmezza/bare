# Add a route or feature

For a minimal route, start with the [HTTP guide](../../../docs/http.md#add-a-route). Use the [REST API or Webmaster recipes](../../../docs/starter-recipes.md) for a compiling reference with SQLite. The workspace steps below use a team project.

Use the issue feature as the compiling reference. Find route metadata in [routes.c](../../../starters/team/routes.c), generated field declarations in [contracts.json](../../../starters/team/contracts.json), HTML adapters in [web.c](../../../starters/team/web.c), JSON adapters in [api.c](../../../starters/team/api.c), and service policies and SQL in [issues.c](../../../starters/team/issues.c). The issue edit form is [edit_fields.html](../../../starters/team/templates/edit_fields.html).

1. Declare each route's method, path and access. In API routes, specify the named input and output and mark array responses.
2. Declare accepted fields in the form and JSON contracts. Match `source: "path"` field names to route parameter names. Keep database columns and response allowlists separate. An optional field generates `has_field`; preserve the current value when a partial update omits it.
3. Declare field rules in the contract. Text supports byte bounds, `nonblank`, `format`, `choices` and an app `check` function. Signed integers support inclusive bounds and `check`. Use `array` with `items` and `max_items` for lists, `object` with `fields` for nested groups, `nullable` when `null` differs from omission, and `"unknown": "ignore"` for third-party payloads. A machine route binds URL-encoded posts with the same contract. Use the generated `*_bind_checked()` for field-level 422 feedback, or `*_bind()` for a status only. Use `*_validate()` when a native caller constructs the typed input. Pass typed input to the same service from both transports. [Validation guide](../../../docs/validation.md)
4. Validate privileges in the write transaction after loading scoped state. Filter SQL queries by workspace before applying a limit. Maintain matching visibility rules for singular reads and list queries.
5. Add form fields to the issue form and pass their values through escaped template slots. Put `{{{csrf_field}}}` inside a session form. The starter verifies it before the handler. Full views use the layout. Preserve the `#issue-editor` wrapper on a successful htmx edit or a 422 validation response. [Session forms](../../../docs/sessions.md#protect-a-browser-write) · [Render HTML or htmx fragments](../../../docs/html.md)
   For a list or a view whose shape depends on data, write it with the builder instead of hand-written buffer calls: `bare_buffer page = {0};`, `bare_html_format(&page, "<li>%s</li>", row.name)` for each row, then `return bare_html_reply(request, 200, &page);`. The format must be a literal; string arguments are escaped. Put user links through `bare_html_url()` or `bare_html_attr(&page, "href", url)`, use `bare_html_raw()` only for another view's output, and keep user data out of `<script>`, `<style>`, `on*` and `style` attributes. [Build HTML in C](../../../docs/html.md#build-html-in-c)
6. For an owner-only field, preserve it on omitted input and reject supplied changes by other roles. If only owners may see it, use an optional output field and leave its presence flag clear for other actors. Keep the value out of their HTML as well. Cover both transports and a cross-workspace attempt in [tests.c](../../../starters/team/tests.c).

Verify with `bare test`, `bare check`, and `bare test --profile api`. Re-run OpenAPI and check its contract after changing public fields. Read the [schema recipe](schema.md) when a field needs persisted storage.

For a redirect to a registered route, give the destination a `.name` and use `bare_url_for()`. Pass raw parameters and set the public origin for absolute links. Verify the name with `bare explain route GET '/workspaces/{workspace_id}/issues/{issue_id}' --json`. [Named routes](../../../docs/http.md#link-to-a-named-route)

Generate an editable workspace resource with `bare generate crud issue_label --field title:text:80 --field rank:i64 --field active:bool`. Review the generated policy and drafts. For a fresh project, run:

```sh
cp features/issue_label/create.sql.draft migrations/0020_issue_label.sql
printf '#include "issue_label/routes.inc"\n' >> features/routes.inc
bare test
python3 features/issue_label/test.py build/app
```

Choose the next migration number for a populated project. The test applies migrations to a separate SQLite fixture and checks scoped lists, individual reads, writes and role denials. Use `bare test --profile api` and `python3 features/issue_label/test.py build/api/app` to verify the API-only build. [CRUD walkthrough](../../../docs/crud.md)

Protected responses use `Cache-Control: private, no-store` automatically. Leave that header to the runtime. For socket tests of loopback writes, send `Origin` equal to the server's bound HTTP origin. Mark a webhook or script route `.machine = true` so a write without `Origin` and without `Cookie` reaches it, then authenticate it with a bearer guard or a path token. Use `BARE_OPTIONAL_SESSION` for a page that serves visitors and members: the handler sees an actor only after a successful guard. Serve embedded CSS and scripts with `bare_asset_reply(request, &app_css_asset, false)`. [Routes guide](../../../docs/http.md#accept-a-webhook-or-script-write)

## Test policies using a fresh fixture

Use `app_test_open()`, `app_test_as()` and `app_test_send()` to exercise actual app handlers from C. Select the same-workspace member, the outsider and the owner. Check denied responses and inspect the queue or captured mail after an allowed change. Verify with `bare test` and `bare test --profile api`. Run `bare demo` to seed equivalent data in `build/demo.db` for manual API calls.

[Compiling fixture cases](../../../starters/team/tests.c) · [Test kit contract](../../../starters/team/testkit.h)

## Protect edits and retries

Read the resource and save its `ETag`. Send that value as `If-Match` on PATCH or DELETE. The HTML form carries the same revision. Return 412 for a stale copy and 428 for an absent tag. Check the revision inside the same writer transaction as current policy and the mutation. An optional `Idempotency-Key` for issue REST writes replays the success for identical input without repeating its job. Start with the [issue service](../../../starters/team/issues.c) and run `bare test` to verify the stale and replay paths.
