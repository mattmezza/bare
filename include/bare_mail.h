#ifndef BARE_MAIL_H
#define BARE_MAIL_H
#include "bare_template.h"

typedef struct { bare_str from, to, subject, body, html; } bare_mail;
typedef struct {
    void *context;
    bare_status (*send)(void *, const bare_request *, const bare_mail *);
} bare_mail_driver;

typedef struct { bare_str subject, text, html; } bare_mail_template;
typedef struct { bare_str subject, text, html; } bare_mail_content;

/* Select a locale before rendering. Templates are trusted application assets.
 * {{name}} substitutes text in the subject and plain body, and HTML-escapes it
 * in the HTML body. Missing fields and raw substitutions are errors. Use
 * app-validated URLs in quoted href attributes. Keep values out of CSS and JS.
 * Inputs are borrowed during the call. On success, out owns its three views
 * until destroy. Pass a fresh out or destroy its previous contents first.
 * Subject is limited to 240 bytes, bodies to 64 KiB combined. HTML is optional. */
bare_status bare_mail_render(const bare_mail_template *, const bare_template_field *, size_t, bare_mail_content *out);
void bare_mail_content_destroy(bare_mail_content *);

/* Checks the plain addr-spec subset supported by the SMTP driver. */
bool bare_mail_address(bare_str);
/* body is UTF-8 plain text and html is its optional HTML alternative.
 * Send is synchronous. The driver uses borrowed views on the caller's thread. */
bare_status bare_mail_send(const bare_mail_driver *, const bare_request *, const bare_mail *);

typedef bare_status (*bare_mail_sink)(void *, bare_str);
/* Emit a UTF-8 MIME message for plain addr-spec From and To, with an optional
 * multipart/alternative HTML body. Mail is borrowed for the call. Sink views
 * expire when each callback returns. A sink error can leave partial output. */
bare_status bare_mail_write(const bare_mail *, bare_mail_sink, void *);
#endif
