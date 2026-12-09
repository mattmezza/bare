---
description: Render an escaped HTML template and choose a full page or an htmx fragment in C.
---

# HTML and htmx

Pass a template name and a few named values to `bare_html()`. The renderer escapes values in HTML text and quoted attributes and builds the response during the call.

## Render a page

Use `bare_html.h`. Given a `bare_templates` collection with a template named `profile`, the handler can return it directly.

```c
const bare_html_field fields[] = {
    {.name = "display_name", .value = BARE_STR("Riley & Sam")},
};
return bare_html(request, 200, templates, "profile", fields, 1);
```

In a browser starter, name the file `templates/profile.html`. The build adds it to `app_templates`. Under `bare dev`, use the active template collection from the app's development helper. The [Webmaster starter](starter-recipes.md#webmaster) wires this to the same handler. An embedder can supply its own immutable template collection. [HTML API](../include/bare_html.h)

## Reuse a fragment

Put the section you want to replace in `templates/profile_card.html`.

```html
<section id="profile-card">
  <h1>{{display_name}}</h1>
</section>
```

Include it inside the body of `templates/profile.html` using `{{>profile_card}}`. Both templates receive the same fields. For a layout with separately rendered content, use `bare_html_render()` and pass its result as a field with `.trusted_html = true`. Keep raw slots such as `{{{content}}}` for trusted render results. Put user data in escaped slots.

Choose the template based on whether the caller wants only the fragment.

```c
const char *view = bare_htmx_fragment(request) ? "profile_card" : "profile";
bare_response *response = bare_html(request, 200, templates, view, fields, 1);
if (bare_htmx_vary(response) != BARE_OK) {
    return bare_error(request, BARE_INTERNAL);
}
return response;
```

A targeted htmx 4 partial request gets the card. A direct visit or history restoration gets the complete page. The `Vary` helper marks the request headers that select the representation. Personalized responses should keep their private cache policy. [HTTP and application caching](caching.md#keep-authorization-on-the-request-path)

## Return a form error or a redirect

Bind fields the same way you would for a JSON handler. On validation failure, render the form again with its messages and HTTP 422. For an htmx form, target its wrapper, return the same wrapper in the fragment and configure the client to swap a 422 response. Include the [CSRF field](sessions.md#protect-a-browser-write) in session-authenticated forms.

Call `bare_htmx_redirect(request, "/sign-in")` to redirect an expired session. A normal document request receives an HTTP redirect. An htmx request receives the `HX-Redirect` instruction to navigate the whole browser.

[Validate a form](validation.md) · [Complete browser interaction](issue-editor.md#follow-the-edit-in-a-browser)

## Serve CSS and scripts

The build embeds the compiled Tailwind CSS, htmx and, in the webmaster starter, Alpine. Each comes with a `bare_asset` that holds the bytes, a gzip copy and a content hash ETag. Reply with it from a public GET route.

```c
static bare_response *css(bare_request *request)
{
    return bare_asset_reply(request, &app_css_asset, false);
}
```

The browser revalidates with `If-None-Match` and gets a 304 while the file is unchanged. A client that accepts gzip receives the compressed copy with `Content-Encoding: gzip` and `Vary: Accept-Encoding`. With `false`, responses carry `Cache-Control: no-cache`. Pass `true` only when the page links to a URL that changes with the content, such as `/assets/app.css?v=` followed by the hash inside `app_css_asset.etag`. The browser then caches the file for a year without asking again.

`tools/embed.py` writes these assets into `build/assets.gen.c`. Hashes and gzip use only the file bytes, so a rebuild of the same input produces the same output. [File and asset API](../include/bare_files.h)
