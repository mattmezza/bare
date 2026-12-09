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

/* HTML builder. Each writer appends to a caller-owned bare_buffer and does
 * nothing once the buffer has failed. Escaped output replaces & < > " ' with
 * entities and a NUL byte with U+FFFD, which is safe in element text and in
 * double- or single-quoted attribute values. It is not safe inside <script>
 * or <style>, in event handler or style attributes, in unquoted attribute
 * values, or as a CSS or JavaScript URL. Keep values out of those places. */

/* The format is trusted markup: pass a string literal. %s, %.*s and %c
 * arguments are escaped. A NULL %s writes nothing. Integer, floating point
 * and %% conversions, flags, width and precision work as in printf. %n, %p,
 * wide characters and other conversions mark the buffer failed. */
void bare_html_format(bare_buffer *, const char *format, ...)
    __attribute__((format(printf, 2, 3)));
void bare_html_text(bare_buffer *, const char *text); /* Escaped. NULL writes nothing. */
void bare_html_text_str(bare_buffer *, bare_str text);
/* Writes ` name="value"` with the value escaped. A NULL value writes nothing.
 * The name must be 1-64 bytes of lowercase letters, digits, '-' and ':',
 * starting with a letter. Names that run script or CSS mark the buffer
 * failed: on*, style, srcdoc, srcset, hx-on*, hx-vals, hx-headers, hx-vars,
 * hx-trigger, their data-hx- forms, and x-* (Alpine). href, src,
 * action, formaction, poster, cite, data and xlink:href values are checked as
 * bare_html_url does. */
void bare_html_attr(bare_buffer *, const char *name, const char *value);
/* Writes an escaped URL for a quoted href or src value and returns true when
 * it is http:, https:, mailto: or a relative reference, including //host.
 * Scheme matching ignores case, leading spaces and control characters, and
 * tabs and newlines anywhere, as browsers do. Any other scheme, or a ':'
 * before the first '/', '?' or '#', writes about:invalid and returns false.
 * NULL writes nothing and returns false. This blocks script URLs, not links
 * to other sites: build redirects from local paths. */
bool bare_html_url(bare_buffer *, const char *url);
/* Appends trusted markup unchanged, such as another view's output or an app
 * constant. Never pass request, database or user data. */
void bare_html_raw(bare_buffer *, bare_str trusted);
/* Copies the document into a request-owned text/html response with the
 * status, then frees the buffer. A failed buffer returns a 500 error. */
bare_response *bare_html_reply(bare_request *, int status, bare_buffer *);
#endif
