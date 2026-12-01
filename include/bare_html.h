#ifndef BARE_HTML_H
#define BARE_HTML_H
#include "bare.h"

typedef struct { const char *name; bare_str content; } bare_template;
typedef struct { const bare_template *entries; size_t count; } bare_templates;
typedef struct {
    const char *name;
    bare_str value;
    bool trusted_html; /* Explicit opt-in for pre-rendered or application-owned markup. */
} bare_html_field;

/* Template syntax uses {{name}} for escaped text/quoted text attributes,
 * {{{name}}} for trusted markup, and {{>name}} for includes. Templates are
 * trusted app code. Keep values out of JS, CSS and URL schemes. All inputs
 * need to live only for the synchronous render. */
bare_status bare_html_render(bare_request *, const bare_templates *, const char *name,
                             const bare_html_field *, size_t, bare_str *out);
bare_response *bare_html(bare_request *, int status, const bare_templates *, const char *name,
                         const bare_html_field *, size_t);
bool bare_htmx_request(const bare_request *);
bool bare_htmx_fragment(const bare_request *);
bare_response *bare_htmx_redirect(bare_request *, const char *local_path);
bare_status bare_htmx_vary(bare_response *);
#endif
