#ifndef BARE_HTML_H
#define BARE_HTML_H
#include "bare_template.h"

typedef struct { const char *name; bare_str content; } bare_template;
typedef struct { const bare_template *entries; size_t count; } bare_templates;
typedef bare_template_field bare_html_field;

/* Template syntax uses {{name}} for escaped text/quoted text attributes,
 * {{{name}}} for trusted markup, and {{>name}} for includes. Templates are
 * trusted app code. Keep values out of JS, CSS and URL schemes. All inputs
 * need to live only for the synchronous render. Inside a protected form,
 * {{{csrf_field}}} inserts the hidden input from the verified session.
 * Rendering this field without a session token fails. */
bare_status bare_html_render(bare_request *, const bare_templates *, const char *name,
                             const bare_html_field *, size_t, bare_str *out);
bare_response *bare_html(bare_request *, int status, const bare_templates *, const char *name,
                         const bare_html_field *, size_t);
bool bare_htmx_request(const bare_request *);
bool bare_htmx_fragment(const bare_request *);
bare_response *bare_htmx_redirect(bare_request *, const char *local_path);
bare_status bare_htmx_vary(bare_response *);
#endif
