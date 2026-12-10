---
description: Render escaped HTML from a template or from C, and choose a full page or an htmx fragment.
---

# HTML and htmx

Pass a template name and a few named values to `bare_html()`. The renderer escapes values in HTML text and quoted attributes and builds the response during the call. For lists and other views shaped by data, [build the HTML in C](#build-html-in-c).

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

## Build HTML in C

Templates have no loops. For a list, a table or any view that branches on data, write the markup in C with the builder in `bare_html.h`. This handler renders one link per project.

```c
static bare_response *projects(bare_request *request)
{
    bare_buffer page = {0};
    bare_html_format(&page, "<h1>%s</h1><ul>", workspace_name);
    for (size_t i = 0; i < count; ++i) {
        bare_html_format(&page, "<li><a href=\"/projects/%lld\" title=\"%s\">%s</a> (%d open)</li>",
                         rows[i].id, rows[i].summary, rows[i].name, rows[i].open);
    }
    bare_html_raw(&page, BARE_STR("</ul>"));
    return bare_html_reply(request, 200, &page);
}
```

A project called `<b>Q&A</b>` appears as text, not bold markup. The format is markup you wrote, so pass a string literal. Every `%s`, `%.*s` and `%c` argument is escaped: `&`, `<`, `>`, `"` and `'` become entities, which is safe in element text and in quoted attribute values. Numbers format as in `printf`, and the compiler checks each argument against its conversion. A `NULL` string writes nothing.

`bare_html_reply()` sends the buffer as `text/html; charset=utf-8` and frees it. When any write failed, from memory, the 16 MiB `BARE_BUFFER_MAX` ceiling or an unsupported conversion such as `%p` or `%n`, the client gets a 500 instead of a partial page. To use the output elsewhere, read `page.data` and `page.len`, check `page.failed` and call `bare_buffer_free()`.

The other writers cover the remaining places a value can go.

| Writer | Writes | Use it for |
| --- | --- | --- |
| `bare_html_text(&page, s)` | `s` escaped | Text with no surrounding markup. `bare_html_text_str()` takes a `bare_str`, such as a request parameter |
| `bare_html_attr(&page, "title", s)` | ` title="s"` with `s` escaped | Optional attributes. A `NULL` value writes nothing |
| `bare_html_url(&page, url)` | `url` escaped, or `about:invalid` | A user-supplied link inside `href="..."` or `src="..."` |
| `bare_html_raw(&page, trusted)` | `trusted` unchanged | Markup from another view or a constant in your code |

`bare_html_url()` accepts `http:`, `https:` and `mailto:` URLs and relative references such as `/path`, `../file`, `?q=1`, `#top` and `//host/path`. It writes `about:invalid` and returns `false` for any other scheme, including `javascript:` and `data:`, in any case and with spaces, tabs or newlines hidden inside, as browsers read them. `bare_html_attr()` applies the same check to `href`, `src`, `action`, `formaction`, `poster`, `cite`, `data` and `xlink:href`. It fails the buffer for names that are not lowercase letters, digits, `-` and `:`, and for attributes that run script or CSS: `on*`, `style`, `srcdoc`, `srcset`, htmx's `hx-on*`, `hx-vals`, `hx-headers`, `hx-vars` and `hx-trigger`, and Alpine's `x-*`.

```c
bare_html_raw(&page, BARE_STR("<a"));
bare_html_attr(&page, "href", profile.website); /* about:invalid for javascript: */
bare_html_attr(&page, "aria-current", is_current ? "page" : NULL);
bare_html_format(&page, ">%s</a>", profile.name);
```

The builder does not make a value safe inside `<script>` or `<style>`, in an event handler or `style` attribute written in the format string, in an unquoted attribute or in a CSS `url()`. Keep user data out of those places, or pass it in a `data-` attribute and read it from a static script. `bare_html_url()` stops script URLs, not links to other sites: build redirects from your own paths.

Use a template when the page is mostly fixed markup with a few values, and the builder when its shape depends on the data. They combine: render a list with the builder and pass `page.data` to a template field with `.trusted_html = true`, or append a `bare_html_render()` result with `bare_html_raw()`.

## Serve CSS and scripts

The build embeds the compiled Tailwind CSS, htmx and, in the webmaster starter, Alpine. Each comes with a `bare_asset` that holds the bytes, a gzip copy and a content hash ETag. Reply with it from a public GET route.

When using a custom browser build, pass only the standard assets you serve. For example, `python3 tools/embed.py build/assets.gen.c --templates templates --css build/app.css` embeds templates and CSS. Add `--htmx`, `--alpine` or `--file-script` when the app uses the corresponding assets.

Embed your project's own scripts, manifest, fonts or icons in a separate source file.

```sh
python3 tools/embed.py build/browser.gen.c --assets build/app.js assets/manifest.webmanifest assets/icon.png
```

Compile the generated source alongside the app. It exports `app_assets` as an array of `bare_named_asset` and `app_asset_count` as a `size_t`. Each entry contains the file's basename and a `bare_asset` with the original bytes, MIME type and ETag. Pass the matched entry's `.asset` to `bare_asset_reply()`. Basenames must be unique and use letters, digits, underscores, hyphens or dots. The embedder adds gzip for compressible types when it saves space. Each representation can be up to 16 MiB and is sent directly from the asset's static storage. Generated responses still use the server's `max_response` setting.

```c
static bare_response *css(bare_request *request)
{
    return bare_asset_reply(request, &app_css_asset, false);
}
```

The browser revalidates with `If-None-Match` and gets a 304 while the file is unchanged. A client that accepts gzip receives the compressed copy with `Content-Encoding: gzip` and `Vary: Accept-Encoding`. With `false`, responses carry `Cache-Control: no-cache`. Pass `true` only when the page links to a URL that changes with the content, such as `/assets/app.css?v=` followed by the hash inside `app_css_asset.etag`. The browser then caches the file for a year without asking again.

`tools/embed.py` writes these assets into `build/assets.gen.c`. Hashes and gzip use only the file bytes, so a rebuild of the same input produces the same output. [File and asset API](../include/bare_files.h)
