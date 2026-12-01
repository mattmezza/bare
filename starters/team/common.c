#include "app.h"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <stdio.h>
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

static void hex(const unsigned char binary[32], char output[65])
{
    for (unsigned i = 0; i < 32; ++i) snprintf(output + i * 2, 3, "%02x", binary[i]);
}

bare_status app_secret(char output[65])
{
    unsigned char binary[32];
    if (RAND_bytes(binary, sizeof(binary)) != 1) return BARE_INTERNAL;
    hex(binary, output);
    OPENSSL_cleanse(binary, sizeof(binary));
    return BARE_OK;
}

bool app_digest(bare_str secret, char output[65])
{
    if (secret.len != 64 || !secret.data) return false;
    for (size_t i = 0; i < secret.len; ++i) {
        if (!strchr("0123456789abcdef", secret.data[i]) || !secret.data[i]) return false;
    }
    unsigned char binary[32];
    size_t len = 0;
    if (!EVP_Q_digest(NULL, "SHA256", NULL, secret.data, secret.len, binary, &len) ||
        len != sizeof(binary)) return false;
    hex(binary, output);
    OPENSSL_cleanse(binary, sizeof(binary));
    return true;
}

bool app_csrf(const actor *identity, bare_str csrf)
{
    return identity && !identity->api && csrf.data && csrf.len == 64 &&
           CRYPTO_memcmp(identity->csrf, csrf.data, csrf.len) == 0;
}

const char *app_translate(const char *locale, const char *key)
{
    bool german = locale && !strcmp(locale, "de");
    if (!strcmp(key, "issue_changed")) return german ? "Vorgang geändert" : "Issue changed";
    if (!strcmp(key, "issues")) return german ? "Vorgänge" : "Issues";
    if (!strcmp(key, "workspaces")) return german ? "Arbeitsbereiche" : "Workspaces";
    return key;
}
