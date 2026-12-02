#ifndef APP_MAIL_TEMPLATES_H
#define APP_MAIL_TEMPLATES_H
#include "bare_mail.h"

typedef struct {
    const char *name, *locale;
    bare_mail_template view;
} app_mail_template;

extern const app_mail_template app_mail_templates[];
extern const size_t app_mail_template_count;

/* Jobs fall back to English for an unknown or empty locale. */
bare_status app_render_invitation(const char *locale, bare_str workspace, bare_str origin,
                                  bare_str code, bare_mail_content *);
bare_status app_render_issue_changed(const char *locale, bare_str issue, bare_mail_content *);
bare_status app_mail_check(void);
/* Render predeclared fixture data to stdout, without opening app state. */
bare_status app_mail_preview(const char *name, const char *locale, const char *format);

/* Publish one private capture per job ID, including across worker retries. */
bare_status app_capture_mail(const char *directory, int64_t id, const bare_mail *);
#endif
