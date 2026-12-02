#include "mail_templates.h"
#include "app.h"

#include <stdio.h>
#include <string.h>

static const bare_mail_template *lookup(const char *name, const char *locale, bool fallback_to_english)
{
    const bare_mail_template *english = NULL;
    for (size_t i = 0; i < app_mail_template_count; ++i) {
        const app_mail_template *entry = &app_mail_templates[i];
        if (strcmp(name, entry->name)) continue;
        if (locale && !strcmp(locale, entry->locale)) return &entry->view;
        if (!strcmp(entry->locale, "en")) english = &entry->view;
    }
    return fallback_to_english ? english : NULL;
}

bare_status app_render_invitation(const char *locale, bare_str workspace, bare_str origin,
                                  bare_str code, bare_mail_content *out)
{
    /* The configured origin has an app-validated http(s) scheme and no path. */
    const bare_template_field fields[] = {
        {.name = "workspace", .value = workspace},
        {.name = "origin", .value = origin},
        {.name = "code", .value = code},
    };
    return bare_mail_render(lookup("invitation", locale, true), fields, 3, out);
}

bare_status app_render_issue_changed(const char *locale, bare_str issue, bare_mail_content *out)
{
    const bare_template_field fields[] = {{.name = "issue", .value = issue}};
    return bare_mail_render(lookup("issue_changed", locale, true), fields, 1, out);
}

static bare_status print_bytes(void *context, bare_str bytes)
{
    FILE *out = context;
    return !bytes.len || fwrite(bytes.data, 1, bytes.len, out) == bytes.len ? BARE_OK : BARE_IO;
}

static bare_status render_sample(const char *name, const char *locale, bare_mail_content *out)
{
    if (!strcmp(name, "invitation"))
        return app_render_invitation(locale, BARE_STR("sample-workspace"), BARE_STR("https://example.test"),
                                     BARE_STR("PREVIEW-NOT-A-LIVE-CODE"), out);
    if (!strcmp(name, "issue_changed"))
        return app_render_issue_changed(locale, BARE_STR("sample-workspace/sample-issue"), out);
    return BARE_NOT_FOUND;
}

bare_status app_mail_check(void)
{
    for (size_t i = 0; i < app_mail_template_count; ++i) {
        const app_mail_template *entry = &app_mail_templates[i];
        bare_mail_content content;
        bare_status status = render_sample(entry->name, entry->locale, &content);
        if (status == BARE_NOT_FOUND) continue;
        if (status != BARE_OK) {
            fprintf(stderr, "mail_templates/%s/%s: could not render the preview (status %d).\n",
                    entry->name, entry->locale, status);
            return status;
        }
        bare_mail_content_destroy(&content);
    }
    return BARE_OK;
}

bare_status app_mail_preview(const char *name, const char *locale, const char *format)
{
    bool text = !strcmp(format, "text");
    bool html = !strcmp(format, "html");
    if (!text && !html && strcmp(format, "eml")) return BARE_INVALID;
    if (!lookup(name, locale, false)) return BARE_NOT_FOUND;

    bare_mail_content content;
    bare_status status = render_sample(name, locale, &content);
    if (status != BARE_OK) return status;

    if (text) status = print_bytes(stdout, content.text);
    else if (html) status = content.html.len ? print_bytes(stdout, content.html) : BARE_NOT_FOUND;
    else {
        const bare_mail mail = {.from = BARE_STR("sender@example.test"), .to = BARE_STR("recipient@example.test"),
            .subject = content.subject, .body = content.text, .html = content.html};
        status = bare_mail_write(&mail, print_bytes, stdout);
    }
    if (status == BARE_OK && fflush(stdout)) status = BARE_IO;
    bare_mail_content_destroy(&content);
    return status;
}
