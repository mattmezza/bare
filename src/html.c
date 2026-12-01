#include "bare_html.h"
#include "internal.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    char *data;
    size_t len, capacity;
} document;

static bool append(document *doc, bare_str value)
{
    if (value.len > 1024 * 1024 - doc->len || (value.len && !value.data)) return false;
    size_t needed = doc->len + value.len + 1;
    if (needed > doc->capacity) {
        size_t capacity = doc->capacity ? doc->capacity * 2 : 512;
        if (capacity < needed) capacity = needed;
        char *next = realloc(doc->data, capacity);
        if (!next) return false;
        doc->data = next;
        doc->capacity = capacity;
    }
    if (value.len) memcpy(doc->data + doc->len, value.data, value.len);
    doc->len += value.len;
    doc->data[doc->len] = '\0';
    return true;
}

static bool escape(document *doc, bare_str text)
{
    if (text.len && !text.data) return false;
    for (size_t i = 0; i < text.len; ++i) {
        bare_str replacement = {text.data + i, 1};
        switch (text.data[i]) {
        case '&': replacement = BARE_STR("&amp;"); break;
        case '<': replacement = BARE_STR("&lt;"); break;
        case '>': replacement = BARE_STR("&gt;"); break;
        case '"': replacement = BARE_STR("&quot;"); break;
        case '\'': replacement = BARE_STR("&#39;"); break;
        case 0: replacement = BARE_STR("&#xfffd;"); break;
        }
        if (!append(doc, replacement)) return false;
    }
    return true;
}

static bool equals(bare_str value, const char *name)
{
    return value.data && strlen(name) == value.len && !memcmp(value.data, name, value.len);
}

static const bare_template *lookup(const bare_templates *templates, bare_str name)
{
    for (size_t i = 0; i < templates->count; ++i) {
        if (equals(name, templates->entries[i].name)) return &templates->entries[i];
    }
    return NULL;
}

static bool render(document *doc, const bare_templates *templates, const bare_template *view,
                   const bare_html_field *fields, size_t count, unsigned depth)
{
    if (!view || !view->content.data || view->content.len > 1024 * 1024 || depth > 16) return false;
    bare_str rest = view->content;
    while (rest.len) {
        const char *marker = memmem(rest.data, rest.len, "{{", 2);
        if (!marker) return append(doc, rest);
        size_t prefix = (size_t)(marker - rest.data);
        if (!append(doc, (bare_str){rest.data, prefix})) return false;
        rest = (bare_str){marker + 2, rest.len - prefix - 2};
        bool trusted = rest.len && *rest.data == '{';
        bool include = rest.len && *rest.data == '>';
        if (trusted || include) {
            ++rest.data;
            --rest.len;
        }
        size_t delimiter = trusted ? 3 : 2;
        const char *end = memmem(rest.data, rest.len, trusted ? "}}}" : "}}", delimiter);
        if (!end) return false;
        bare_str name = {rest.data, (size_t)(end - rest.data)};
        if (!name.len) return false;
        if (include) {
            if (!render(doc, templates, lookup(templates, name), fields, count, depth + 1)) return false;
        } else {
            size_t i = 0;
            while (i < count && !equals(name, fields[i].name)) ++i;
            if (i == count) return false;
            if (trusted) {
                if (!fields[i].trusted_html || !append(doc, fields[i].value)) return false;
            } else if (!escape(doc, fields[i].value)) return false;
        }
        rest.len -= name.len + delimiter;
        rest.data = end + delimiter;
    }
    return true;
}

bare_status bare_html_render(bare_request *request, const bare_templates *templates, const char *name,
                             const bare_html_field *fields, size_t count, bare_str *out)
{
    if (!name || !templates || !out || (count && !fields)) return BARE_INVALID;
    document doc = {0};
    bool ok = render(&doc, templates, lookup(templates, (bare_str){name, strlen(name)}), fields, count, 0);
    char *copy = ok ? bare_copy(request, (bare_str){doc.data, doc.len}) : NULL;
    free(doc.data);
    if (!copy) return BARE_INTERNAL;
    *out = (bare_str){copy, doc.len};
    return BARE_OK;
}

bare_response *bare_html(bare_request *request, int status, const bare_templates *templates,
                         const char *name, const bare_html_field *fields, size_t count)
{
    bare_str document;
    if (bare_html_render(request, templates, name, fields, count, &document) != BARE_OK)
        return bare_error(request, BARE_INTERNAL);
    return bare_reply(request, status, "text/html; charset=utf-8", document);
}

bool bare_htmx_request(const bare_request *request)
{
    return equals(bare_request_header(request, "HX-Request"), "true");
}

bool bare_htmx_fragment(const bare_request *request)
{
    return bare_htmx_request(request) &&
           equals(bare_request_header(request, "HX-Request-Type"), "partial") &&
           !equals(bare_request_header(request, "HX-History-Restore-Request"), "true");
}

bare_status bare_htmx_vary(bare_response *response)
{
    return bare_response_header(response, "Vary", "HX-Request, HX-Request-Type, HX-History-Restore-Request");
}

bare_response *bare_htmx_redirect(bare_request *request, const char *path)
{
    bare_response *redirect = bare_redirect(request, path);
    if (!redirect || !bare_htmx_request(request)) return redirect;
    bare_response *response = bare_reply(request, 200, "text/plain", BARE_STR(""));
    return bare_response_header(response, "HX-Redirect", path) == BARE_OK &&
           bare_htmx_vary(response) == BARE_OK ? response : NULL;
}
