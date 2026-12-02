#include "bare_html.h"
#include "bare_session.h"
#include "internal.h"
#include "template/render.h"

#include <stdlib.h>
#include <string.h>

static bool equals(bare_str value, const char *name)
{
    return value.data && strlen(name) == value.len && !memcmp(value.data, name, value.len);
}

bare_status bare_html_render(bare_request *request, const bare_templates *templates, const char *name,
                             const bare_html_field *fields, size_t count, bare_str *out)
{
    if (!name || !templates || !out || (count && !fields)) return BARE_INVALID;
    const bare_template *view = bare_template_lookup(templates, (bare_str){name, strlen(name)});
    const bare_render_options options = {.includes = templates, .limit = 1024 * 1024, .html = true,
        .csrf_token = bare_request_csrf(request)};
    bare_str document;
    if (!view || bare_render_template(view->content, &options, fields, count, &document) != BARE_OK)
        return BARE_INTERNAL;
    char *copy = bare_copy(request, document);
    free((void *)document.data);
    if (!copy) return BARE_INTERNAL;
    *out = (bare_str){copy, document.len};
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
