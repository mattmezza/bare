#include "render.h"

#include <openssl/crypto.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char *data;
    size_t len, capacity, limit;
} document;

static bare_status append(document *doc, bare_str value)
{
    if (value.len > doc->limit - doc->len) return BARE_TOO_LARGE;
    if (value.len && !value.data) return BARE_INVALID;
    size_t needed = doc->len + value.len + 1;
    if (needed > doc->capacity) {
        size_t capacity = doc->capacity ? doc->capacity * 2 : 256;
        if (capacity < needed) capacity = needed;
        if (capacity > doc->limit + 1) capacity = doc->limit + 1;
        char *next = realloc(doc->data, capacity);
        if (!next) return BARE_INTERNAL;
        doc->data = next;
        doc->capacity = capacity;
    }
    if (value.len) memcpy(doc->data + doc->len, value.data, value.len);
    doc->len += value.len;
    doc->data[doc->len] = '\0';
    return BARE_OK;
}

static bare_status escape(document *doc, bare_str text)
{
    if (text.len > doc->limit - doc->len) return BARE_TOO_LARGE;
    if (text.len && !text.data) return BARE_INVALID;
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
        bare_status status = append(doc, replacement);
        if (status != BARE_OK) return status;
    }
    return BARE_OK;
}

static bare_status csrf_field(document *doc, bare_str token)
{
    bare_status status = append(doc, BARE_STR("<input type=\"hidden\" name=\"csrf\" value=\""));
    if (status == BARE_OK) status = escape(doc, token);
    if (status == BARE_OK) status = append(doc, BARE_STR("\">"));
    return status;
}

static bool equals(bare_str value, const char *name)
{
    return name && value.data && strlen(name) == value.len && !memcmp(value.data, name, value.len);
}

const bare_template *bare_template_lookup(const bare_templates *templates, bare_str name)
{
    if (!templates || !templates->entries) return NULL;
    for (size_t i = 0; i < templates->count; ++i) {
        if (equals(name, templates->entries[i].name)) return &templates->entries[i];
    }
    return NULL;
}

static bare_status render(document *doc, bare_str rest, const bare_render_options *options,
                          const bare_template_field *fields, size_t count, unsigned depth)
{
    if (!rest.data || depth > 16) return BARE_INVALID;
    if (rest.len > 1024 * 1024) return BARE_TOO_LARGE;
    while (rest.len) {
        const char *marker = memmem(rest.data, rest.len, "{{", 2);
        if (!marker) return append(doc, rest);
        size_t prefix = (size_t)(marker - rest.data);
        bare_status status = append(doc, (bare_str){rest.data, prefix});
        if (status != BARE_OK) return status;
        rest = (bare_str){marker + 2, rest.len - prefix - 2};
        bool trusted = rest.len && *rest.data == '{';
        bool include = rest.len && *rest.data == '>';
        if (trusted || include) {
            if (!options->includes) return BARE_INVALID;
            ++rest.data;
            --rest.len;
        }
        size_t delimiter = trusted ? 3 : 2;
        const char *end = memmem(rest.data, rest.len, trusted ? "}}}" : "}}", delimiter);
        if (!end) return BARE_INVALID;
        bare_str name = {rest.data, (size_t)(end - rest.data)};
        if (!name.len) return BARE_INVALID;
        if (include) {
            const bare_template *view = bare_template_lookup(options->includes, name);
            if (!view) return BARE_INVALID;
            status = render(doc, view->content, options, fields, count, depth + 1);
        } else {
            size_t i = 0;
            while (i < count && !equals(name, fields[i].name)) ++i;
            if (i == count) {
                if (!trusted || !options->csrf_token.data || !equals(name, "csrf_field")) return BARE_INVALID;
                status = csrf_field(doc, options->csrf_token);
            } else {
                if (trusted && !fields[i].trusted_html) return BARE_INVALID;
                status = options->html && !trusted ? escape(doc, fields[i].value) : append(doc, fields[i].value);
            }
        }
        if (status != BARE_OK) return status;
        rest.len -= name.len + delimiter;
        rest.data = end + delimiter;
    }
    return BARE_OK;
}

bare_status bare_render_template(bare_str source, const bare_render_options *options,
                                 const bare_template_field *fields, size_t count, bare_str *out)
{
    document doc = {.limit = options->limit};
    bare_status status = render(&doc, source, options, fields, count, 0);
    if (status == BARE_OK && !doc.data) status = append(&doc, (bare_str){0});
    if (status == BARE_OK) {
        *out = (bare_str){doc.data, doc.len};
    } else if (doc.data) {
        OPENSSL_cleanse(doc.data, doc.len);
        free(doc.data);
    }
    return status;
}
