#include "form.h"
#include "bare_files.h"
#include "bare_session.h"
#include "internal.h"
#include "url.h"

#include <string.h>
#include <strings.h>

bool bare_form_decode(bare_str input, char *output, size_t capacity, size_t *length)
{
    *length = 0;
    for (size_t i = 0; i < input.len; ++i) {
        char c = input.data[i];
        if (c == '%') {
            if (input.len - i < 3) return false;
            int high = bare_hex_digit((unsigned char)input.data[i + 1]);
            int low = bare_hex_digit((unsigned char)input.data[i + 2]);
            if (high < 0 || low < 0) return false;
            c = (char)((high << 4) | low);
            i += 2;
        } else if (c == '+') c = ' ';
        if (!c || *length == capacity) return false;
        output[(*length)++] = c;
    }
    return true;
}

bool bare_media_type(bare_str header, const char *type)
{
    size_t length = strlen(type);
    return header.len >= length && !strncasecmp(header.data, type, length) &&
           (header.len == length || header.data[length] == ';');
}

static bare_status urlencoded_csrf(bare_str body, const char *expected)
{
    if (body.len > BARE_FORM_LIMIT) return BARE_TOO_LARGE;
    bool found = false;
    while (body.len) {
        const char *separator = memchr(body.data, '&', body.len);
        size_t length = separator ? (size_t)(separator - body.data) : body.len;
        const char *equals = memchr(body.data, '=', length);
        if (!equals || equals == body.data) return BARE_FORBIDDEN;
        size_t name_length = (size_t)(equals - body.data);
        char name[4];
        size_t decoded;
        if (name_length >= sizeof(name) && name_length <= sizeof(name) * 3 &&
            bare_form_decode((bare_str){body.data, name_length}, name, sizeof(name), &decoded) &&
            decoded == sizeof(name) && !memcmp(name, "csrf", sizeof(name))) {
            char token[BARE_SECRET_LENGTH];
            if (found || !bare_form_decode((bare_str){equals + 1, length - name_length - 1},
                                           token, sizeof(token), &decoded) ||
                !bare_session_csrf(expected, (bare_str){token, decoded})) return BARE_FORBIDDEN;
            found = true;
        }
        if (!separator) break;
        body = (bare_str){separator + 1, body.len - length - 1};
        if (!body.len) return BARE_FORBIDDEN;
    }
    return found ? BARE_OK : BARE_FORBIDDEN;
}

static bare_status multipart_csrf(bare_request *request, const char *expected)
{
    const bare_multipart *form;
    bare_status status = bare_multipart_parse(request, 32, &form);
    if (status != BARE_OK) return status;
    const bare_part *part = bare_multipart_field(form, "csrf");
    if (bare_part_filename(part).data || bare_part_size(part) != BARE_SECRET_LENGTH)
        return BARE_FORBIDDEN;
    char token[BARE_SECRET_LENGTH];
    size_t count;
    status = bare_part_read(part, 0, token, sizeof(token), &count);
    if (status != BARE_OK) return status;
    return bare_session_csrf(expected, (bare_str){token, count}) ? BARE_OK : BARE_FORBIDDEN;
}

bare_status bare_verify_csrf(bare_request *request)
{
    if (!request->app->protect_session_writes ||
        (request->route->access != BARE_SESSION && request->route->access != BARE_WORKSPACE_MEMBER &&
         request->route->access != BARE_OPTIONAL_SESSION) ||
        request->method == BARE_GET || request->method == BARE_HEAD || request->method == BARE_OPTIONS)
        return BARE_OK;
    const char *expected = request->csrf_token;
    if (!expected) return BARE_FORBIDDEN;
    bare_str header = bare_request_header(request, "X-CSRF-Token");
    bare_str type = bare_request_header(request, "Content-Type");
    bare_status status = BARE_FORBIDDEN;
    if (header.data) status = bare_session_csrf(expected, header) ? BARE_OK : BARE_FORBIDDEN;
    else if (bare_media_type(type, "application/x-www-form-urlencoded"))
        status = urlencoded_csrf(bare_request_body(request), expected);
    else if (bare_media_type(type, "multipart/form-data"))
        status = multipart_csrf(request, expected);
    request->csrf_verified = status == BARE_OK;
    return status;
}
