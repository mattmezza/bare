#include "bare_url.h"
#include "internal.h"
#include "url.h"

#include <arpa/inet.h>
#include <string.h>

bool bare_url_unreserved(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || (c && strchr("-_.~", c));
}

int bare_hex_digit(unsigned char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static bool path_byte(unsigned char c)
{
    return c >= 32 && c != 127 && c != '/' && c != '\\';
}

bool bare_path_segment_decode(bare_str input, char *output, size_t *length)
{
    size_t count = 0;
    bool dots = true;
    for (size_t i = 0; i < input.len; ++i) {
        unsigned char c = (unsigned char)input.data[i];
        if (c == '%') {
            if (input.len - i < 3) return false;
            int high = bare_hex_digit((unsigned char)input.data[i + 1]);
            int low = bare_hex_digit((unsigned char)input.data[i + 2]);
            if (high < 0 || low < 0) return false;
            c = (unsigned char)((high << 4) | low);
            i += 2;
            if (!path_byte(c)) return false;
        } else if (!bare_url_unreserved(c)) return false;
        dots &= c == '.';
        if (output) output[count] = (char)c;
        ++count;
    }
    if (!count || (dots && count <= 2)) return false;
    if (length) *length = count;
    return true;
}

bool bare_origin_valid(const char *origin)
{
    if (!origin || strnlen(origin, 272) == 272) return false;
    const char *host = !strncmp(origin, "https://", 8) ? origin + 8 :
                       !strncmp(origin, "http://", 7) ? origin + 7 : NULL;
    if (!host || !*host) return false;
    const char *end;
    if (*host == '[') {
        end = strchr(++host, ']');
        char address[INET6_ADDRSTRLEN];
        if (!end || (size_t)(end - host) >= sizeof(address)) return false;
        memcpy(address, host, (size_t)(end - host));
        address[end - host] = '\0';
        struct in6_addr ip;
        if (inet_pton(AF_INET6, address, &ip) != 1) return false;
        ++end;
    } else {
        const char *chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789.-";
        size_t length = strspn(host, chars);
        if (!length || length > 253 || host[0] == '.' || host[length - 1] == '.') return false;
        end = host + length;
    }
    if (!*end) return true;
    if (*end++ != ':') return false;
    size_t digits = strspn(end, "0123456789");
    if (!digits || digits > 5 || end[digits]) return false;
    unsigned port = 0;
    for (size_t i = 0; i < digits; ++i) port = 10 * port + (unsigned)(end[i] - '0');
    return port && port <= 65535;
}

typedef struct { char *data; size_t capacity, length; } url_buffer;

static bool append(url_buffer *buffer, const char *data, size_t length)
{
    if (length > buffer->capacity - buffer->length) return false;
    memcpy(buffer->data + buffer->length, data, length);
    buffer->length += length;
    return true;
}

static bare_status escape(url_buffer *buffer, bare_str value, bool path)
{
    static const char hex[] = "0123456789ABCDEF";
    if ((value.len && !value.data) || (path && (!value.len ||
        (value.len <= 2 && value.data[0] == '.' && value.data[value.len - 1] == '.'))))
        return BARE_BAD_INPUT;
    if (value.len > BARE_LIMIT_TARGET) return BARE_TOO_LARGE;
    for (size_t i = 0; i < value.len; ++i) {
        unsigned char c = (unsigned char)value.data[i];
        if (!c || (path && !path_byte(c))) return BARE_BAD_INPUT;
        if (bare_url_unreserved(c)) {
            if (!append(buffer, value.data + i, 1)) return BARE_TOO_LARGE;
        } else {
            char encoded[] = {'%', hex[c >> 4], hex[c & 15]};
            if (!append(buffer, encoded, sizeof(encoded))) return BARE_TOO_LARGE;
        }
    }
    return BARE_OK;
}

static bare_status build_path(url_buffer *buffer, const char *pattern, const bare_url_options *options)
{
    size_t used = 0;
    while (*pattern) {
        size_t literal = strcspn(pattern, "{");
        if (!append(buffer, pattern, literal)) return BARE_TOO_LARGE;
        pattern += literal;
        if (!*pattern) break;
        const char *end = strchr(++pattern, '}');
        if (!end) return BARE_INVALID;
        const bare_url_param *param = NULL;
        size_t length = (size_t)(end - pattern);
        for (size_t i = 0; i < options->path_count; ++i) {
            const bare_url_param *candidate = &options->path[i];
            if (candidate->name && strlen(candidate->name) == length &&
                !memcmp(candidate->name, pattern, length)) {
                if (param) return BARE_BAD_INPUT;
                param = candidate;
            }
        }
        if (!param) return BARE_BAD_INPUT;
        bare_status status = escape(buffer, param->value, true);
        if (status != BARE_OK) return status;
        ++used;
        pattern = end + 1;
    }
    return used == options->path_count ? BARE_OK : BARE_BAD_INPUT;
}

static bare_status build_query(url_buffer *buffer, const bare_url_options *options)
{
    for (size_t i = 0; i < options->query_count; ++i) {
        const bare_url_param *param = &options->query[i];
        if (!param->name || !*param->name) return BARE_BAD_INPUT;
        if (!append(buffer, i ? "&" : "?", 1)) return BARE_TOO_LARGE;
        bare_status status = escape(buffer, (bare_str){param->name, strlen(param->name)}, false);
        if (status != BARE_OK) return status;
        if (!append(buffer, "=", 1)) return BARE_TOO_LARGE;
        status = escape(buffer, param->value, false);
        if (status != BARE_OK) return status;
    }
    return BARE_OK;
}

bare_status bare_url_for(const bare_app *app, const char *name, const bare_url_options *options,
                         char *buffer, size_t capacity, bare_str *out)
{
    if (out) *out = (bare_str){0};
    if (!buffer || !capacity) return BARE_INVALID;
    *buffer = '\0';
    if (!app || !app->routes || !name || !*name) return BARE_INVALID;
    const bare_url_options defaults = {0};
    if (!options) options = &defaults;
    if (options->path_count > BARE_LIMIT_PARAMS || options->query_count > 64 ||
        (options->path_count && !options->path) || (options->query_count && !options->query))
        return BARE_INVALID;
    const char *pattern = NULL;
    for (size_t i = 0; i < app->route_count; ++i) {
        const bare_route *route = &app->routes[i];
        if (route->name && !strcmp(route->name, name)) {
            pattern = route->path;
            break;
        }
    }
    if (!pattern) return BARE_NOT_FOUND;
    size_t origin_length = 0;
    if (options->absolute) {
        if (!bare_origin_valid(app->public_origin)) return BARE_INVALID;
        origin_length = strlen(app->public_origin);
        if (origin_length >= capacity) return BARE_TOO_LARGE;
        memcpy(buffer, app->public_origin, origin_length);
    }
    size_t available = capacity - origin_length - 1;
    url_buffer target = {.data = buffer + origin_length,
        .capacity = available < BARE_LIMIT_TARGET ? available : BARE_LIMIT_TARGET};
    bare_status status = build_path(&target, pattern, options);
    if (status == BARE_OK) status = build_query(&target, options);
    if (status != BARE_OK) {
        *buffer = '\0';
        return status;
    }
    size_t length = origin_length + target.length;
    buffer[length] = '\0';
    if (out) *out = (bare_str){buffer, length};
    return BARE_OK;
}
