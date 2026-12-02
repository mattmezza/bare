#include "app.h"

#include <string.h>

bare_str app_string(const char *text)
{
    return (bare_str){text, text ? strlen(text) : 0};
}

bool app_equals(bare_str value, const char *expected)
{
    return value.data && value.len == strlen(expected) && !memcmp(value.data, expected, value.len);
}

bool app_slug(bare_str value)
{
    if (!value.data || !value.len || value.len > 40) return false;
    for (size_t i = 0; i < value.len; ++i) {
        char c = value.data[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || (c == '-' && i))) return false;
    }
    return true;
}

bool app_email(bare_str value)
{
    if (!value.data || value.len < 3 || value.len > 254) return false;
    size_t ats = 0;
    for (size_t i = 0; i < value.len; ++i) {
        unsigned char c = (unsigned char)value.data[i];
        if (c <= 32 || c >= 127) return false;
        if (c == '@') {
            if (!i || i + 1 == value.len) return false;
            ++ats;
        }
    }
    return ats == 1;
}

bare_status app_copy_column(const bare_row *row, unsigned index, char *destination, size_t capacity)
{
    bare_value value = bare_row_get(row, index);
    if (value.type != BARE_TEXT || !value.bytes.data || value.bytes.len >= capacity ||
        memchr(value.bytes.data, 0, value.bytes.len)) return BARE_INTERNAL;
    memcpy(destination, value.bytes.data, value.bytes.len);
    destination[value.bytes.len] = '\0';
    return BARE_OK;
}

int64_t app_now(const app_state *app)
{
    return app->clock.now(app->clock.context);
}

bare_status app_secret(char output[65])
{
    return bare_secret_generate(output);
}

bool app_digest(bare_str secret, char output[65])
{
    return bare_secret_digest(secret, output);
}

bool app_csrf(const actor *identity, bare_str csrf)
{
    return identity && !identity->api && bare_session_csrf(identity->csrf, csrf);
}

const char *app_translate(const char *locale, const char *key)
{
    bool german = locale && !strcmp(locale, "de");
    if (!strcmp(key, "issue_changed")) return german ? "Vorgang geändert" : "Issue changed";
    if (!strcmp(key, "issues")) return german ? "Vorgänge" : "Issues";
    if (!strcmp(key, "workspaces")) return german ? "Arbeitsbereiche" : "Workspaces";
    return key;
}
