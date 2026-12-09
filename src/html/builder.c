#include "bare_html.h"

#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static void escape(bare_buffer *buffer, const char *text, size_t length)
{
    size_t start = 0;
    for (size_t i = 0; i < length && !buffer->failed; ++i) {
        bare_str replacement;
        switch (text[i]) {
        case '&': replacement = BARE_STR("&amp;"); break;
        case '<': replacement = BARE_STR("&lt;"); break;
        case '>': replacement = BARE_STR("&gt;"); break;
        case '"': replacement = BARE_STR("&quot;"); break;
        case '\'': replacement = BARE_STR("&#39;"); break;
        case '\0': replacement = BARE_STR("&#xfffd;"); break;
        default: continue;
        }
        bare_buffer_append(buffer, (bare_str){text + start, i - start});
        bare_buffer_append(buffer, replacement);
        start = i + 1;
    }
    bare_buffer_append(buffer, (bare_str){text + start, length - start});
}

static void pad(bare_buffer *buffer, size_t count)
{
    static const char spaces[] = "                                ";
    if (count > BARE_BUFFER_MAX) buffer->failed = true;
    while (count && !buffer->failed) {
        size_t step = count < sizeof(spaces) - 1 ? count : sizeof(spaces) - 1;
        bare_buffer_append(buffer, (bare_str){spaces, step});
        count -= step;
    }
}

/* Escaped string with printf width and precision. Width counts input bytes. */
static void padded(bare_buffer *buffer, const char *text, size_t length, size_t width, bool left)
{
    size_t fill = width > length ? width - length : 0;
    if (!left) pad(buffer, fill);
    escape(buffer, text, length);
    if (left) pad(buffer, fill);
}

static bool digits(const char **cursor, int *out)
{
    long value = 0;
    while (**cursor >= '0' && **cursor <= '9') {
        value = value * 10 + (*(*cursor)++ - '0');
        if (value > INT_MAX) return false;
    }
    *out = (int)value;
    return true;
}

/* Walks the trusted format. Strings are escaped here; numbers are rebuilt as
 * a single conversion with literal width and precision and passed to printf. */
static void format_html(bare_buffer *buffer, const char *format, va_list arguments)
{
    const char *cursor = format;
    while (*cursor && !buffer->failed) {
        const char *percent = strchr(cursor, '%');
        if (!percent) {
            bare_buffer_append(buffer, (bare_str){cursor, strlen(cursor)});
            return;
        }
        bare_buffer_append(buffer, (bare_str){cursor, (size_t)(percent - cursor)});
        cursor = percent + 1;
        if (*cursor == '%') {
            bare_buffer_append(buffer, BARE_STR("%"));
            ++cursor;
            continue;
        }
        char flags[8];
        size_t flag_count = 0;
        bool left = false;
        while (*cursor && strchr("-+ #0", *cursor)) {
            if (flag_count == sizeof(flags) - 2) { buffer->failed = true; return; }
            left |= *cursor == '-';
            flags[flag_count++] = *cursor++;
        }
        int width = -1, precision = -1;
        if (*cursor == '*') {
            ++cursor;
            width = va_arg(arguments, int);
            if (width < 0) {
                if (width == INT_MIN) { buffer->failed = true; return; }
                width = -width;
                if (!left) flags[flag_count++] = '-';
                left = true;
            }
        } else if (*cursor >= '1' && *cursor <= '9' && !digits(&cursor, &width)) {
            { buffer->failed = true; return; }
        }
        flags[flag_count] = '\0';
        if (*cursor == '.') {
            ++cursor;
            if (*cursor == '*') {
                ++cursor;
                precision = va_arg(arguments, int);
                if (precision < 0) precision = -1;
            } else if (!digits(&cursor, &precision)) {
                { buffer->failed = true; return; }
            }
        }
        char length[3] = "";
        if (*cursor && strchr("hljztL", *cursor)) {
            length[0] = *cursor++;
            if ((length[0] == 'h' || length[0] == 'l') && *cursor == length[0]) length[1] = *cursor++;
        }
        const char conversion = *cursor ? *cursor++ : '\0';
        char spec[64];
        int spec_length = snprintf(spec, sizeof(spec), "%%%s", flags);
        if (width >= 0) spec_length += snprintf(spec + spec_length, sizeof(spec) - (size_t)spec_length, "%d", width);
        if (precision >= 0)
            spec_length += snprintf(spec + spec_length, sizeof(spec) - (size_t)spec_length, ".%d", precision);
        size_t room = sizeof(spec) - (size_t)spec_length;
        if (conversion == 's' && !*length) {
            const char *text = va_arg(arguments, const char *);
            if (text)
                padded(buffer, text, precision >= 0 ? strnlen(text, (size_t)precision) : strlen(text),
                       width > 0 ? (size_t)width : 0, left);
        } else if (conversion == 'c' && !*length) {
            const char character = (char)va_arg(arguments, int);
            padded(buffer, &character, 1, width > 0 ? (size_t)width : 0, left);
        } else if (conversion && strchr("di", conversion) && strcmp(length, "L")) {
            intmax_t value;
            if (!strcmp(length, "hh")) value = (signed char)va_arg(arguments, int);
            else if (!strcmp(length, "h")) value = (short)va_arg(arguments, int);
            else if (!strcmp(length, "l")) value = va_arg(arguments, long);
            else if (!strcmp(length, "ll")) value = va_arg(arguments, long long);
            else if (!strcmp(length, "j")) value = va_arg(arguments, intmax_t);
            else if (!strcmp(length, "z")) value = (ptrdiff_t)va_arg(arguments, size_t);
            else if (!strcmp(length, "t")) value = va_arg(arguments, ptrdiff_t);
            else value = va_arg(arguments, int);
            snprintf(spec + spec_length, room, "j%c", conversion);
            bare_buffer_printf(buffer, spec, value);
        } else if (conversion && strchr("ouxX", conversion) && strcmp(length, "L")) {
            uintmax_t value;
            if (!strcmp(length, "hh")) value = (unsigned char)va_arg(arguments, unsigned);
            else if (!strcmp(length, "h")) value = (unsigned short)va_arg(arguments, unsigned);
            else if (!strcmp(length, "l")) value = va_arg(arguments, unsigned long);
            else if (!strcmp(length, "ll")) value = va_arg(arguments, unsigned long long);
            else if (!strcmp(length, "j")) value = va_arg(arguments, uintmax_t);
            else if (!strcmp(length, "z")) value = va_arg(arguments, size_t);
            else if (!strcmp(length, "t")) value = (size_t)va_arg(arguments, ptrdiff_t);
            else value = va_arg(arguments, unsigned);
            snprintf(spec + spec_length, room, "j%c", conversion);
            bare_buffer_printf(buffer, spec, value);
        } else if (conversion && strchr("fFeEgGaA", conversion) && (!*length || !strcmp(length, "l"))) {
            snprintf(spec + spec_length, room, "%c", conversion);
            bare_buffer_printf(buffer, spec, va_arg(arguments, double));
        } else if (conversion && strchr("fFeEgGaA", conversion) && !strcmp(length, "L")) {
            snprintf(spec + spec_length, room, "L%c", conversion);
            bare_buffer_printf(buffer, spec, va_arg(arguments, long double));
        } else {
            { buffer->failed = true; return; } /* %n, %p, %ls, %m, a trailing % and anything unknown. */
        }
    }
}

void bare_html_format(bare_buffer *buffer, const char *format, ...)
{
    if (!buffer || buffer->failed) return;
    if (!format) { buffer->failed = true; return; }
    va_list arguments;
    va_start(arguments, format);
    format_html(buffer, format, arguments);
    va_end(arguments);
}

void bare_html_text(bare_buffer *buffer, const char *text)
{
    if (buffer && text) escape(buffer, text, strlen(text));
}

void bare_html_text_str(bare_buffer *buffer, bare_str text)
{
    if (!buffer) return;
    if (text.len && !text.data) { buffer->failed = true; return; }
    if (text.len) escape(buffer, text.data, text.len);
}

static bool safe_url(const char *url)
{
    while (*url && (unsigned char)*url <= ' ') ++url;
    char scheme[8];
    size_t length = 0;
    for (; *url; ++url) {
        char c = *url;
        if (c == '\t' || c == '\n' || c == '\r') continue;
        if (c == '/' || c == '?' || c == '#') return true;
        if (c == ':') {
            if (length >= sizeof(scheme)) return false;
            scheme[length] = '\0';
            return !strcmp(scheme, "http") || !strcmp(scheme, "https") || !strcmp(scheme, "mailto");
        }
        if (length < sizeof(scheme)) scheme[length] = c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
        ++length;
    }
    return true;
}

bool bare_html_url(bare_buffer *buffer, const char *url)
{
    if (!buffer || !url) return false;
    if (!safe_url(url)) {
        bare_buffer_append(buffer, BARE_STR("about:invalid"));
        return false;
    }
    escape(buffer, url, strlen(url));
    return true;
}

static bool listed(const char *name, const char *const *names)
{
    for (; *names; ++names)
        if (!strcmp(name, *names)) return true;
    return false;
}

/* Attributes whose values run script or CSS, including htmx and Alpine. */
static bool dangerous_attribute(const char *name)
{
    static const char *const exact[] = {"style", "srcdoc", "srcset", "hx-vals", "hx-headers",
        "hx-vars", "hx-trigger", NULL};
    if (!strncmp(name, "data-hx-", 8)) name += 5;
    return !strncmp(name, "on", 2) || !strncmp(name, "hx-on", 5) || !strncmp(name, "x-", 2) ||
           listed(name, exact);
}

static bool valid_attribute(const char *name)
{
    size_t length = strspn(name, "abcdefghijklmnopqrstuvwxyz0123456789-:");
    return *name >= 'a' && *name <= 'z' && length <= 64 && !name[length] && !dangerous_attribute(name);
}

void bare_html_attr(bare_buffer *buffer, const char *name, const char *value)
{
    static const char *const urls[] = {"href", "src", "action", "formaction", "poster", "cite",
        "data", "xlink:href", NULL};
    if (!buffer || buffer->failed) return;
    if (!name || !valid_attribute(name)) { buffer->failed = true; return; }
    if (!value) return;
    bare_buffer_printf(buffer, " %s=\"", name);
    if (listed(name, urls)) bare_html_url(buffer, value);
    else escape(buffer, value, strlen(value));
    bare_buffer_append(buffer, BARE_STR("\""));
}

void bare_html_raw(bare_buffer *buffer, bare_str trusted)
{
    bare_buffer_append(buffer, trusted);
}

bare_response *bare_html_reply(bare_request *request, int status, bare_buffer *document)
{
    bare_response *response = !document || document->failed ? bare_error(request, BARE_INTERNAL) :
        bare_reply(request, status, "text/html; charset=utf-8",
                   (bare_str){document->data ? document->data : "", document->len});
    bare_buffer_free(document);
    return response;
}
