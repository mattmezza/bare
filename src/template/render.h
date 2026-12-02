#ifndef BARE_INTERNAL_TEMPLATE_RENDER_H
#define BARE_INTERNAL_TEMPLATE_RENDER_H
#include "bare_html.h"

typedef struct {
    const bare_templates *includes;
    size_t limit;
    bool html;
    bare_str csrf_token;
} bare_render_options;

const bare_template *bare_template_lookup(const bare_templates *, bare_str name);
/* Return a malloc-owned, NUL-terminated string. */
bare_status bare_render_template(bare_str source, const bare_render_options *,
                                 const bare_template_field *, size_t, bare_str *out);
#endif
