#include "internal.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

struct bare_allocation {
    struct bare_allocation *next;
    void *data;
};

uint64_t bare_now_ms(void)
{
    struct timespec time;
    clock_gettime(CLOCK_MONOTONIC, &time);
    return (uint64_t)time.tv_sec * 1000 + (uint64_t)time.tv_nsec / 1000000;
}

static bare_str view(const char *value)
{
    return (bare_str){value, value ? strlen(value) : 0};
}

void bare_request_init(bare_request *request, const bare_app *app, bare_method method,
                       size_t max_response)
{
    *request = (bare_request){.app = app, .method = method, .max_response = max_response};
    atomic_init(&request->cancelled, false);
}

void bare_request_clear(bare_request *request)
{
    struct bare_allocation *allocation = request->allocations;
    while (allocation) {
        struct bare_allocation *next = allocation->next;
        free(allocation->data);
        free(allocation);
        allocation = next;
    }
}

void *bare_request_alloc(bare_request *request, size_t size)
{
    if (!size || size > BARE_LIMIT_ALLOC - request->bytes_allocated) {
        return NULL;
    }
    struct bare_allocation *allocation = malloc(sizeof(*allocation));
    if (!allocation) {
        return NULL;
    }
    allocation->data = calloc(1, size);
    if (!allocation->data) {
        free(allocation);
        return NULL;
    }
    allocation->next = request->allocations;
    request->allocations = allocation;
    request->bytes_allocated += size;
    return allocation->data;
}

char *bare_copy(bare_request *request, bare_str value)
{
    if (value.len >= BARE_LIMIT_ALLOC || (value.len && !value.data)) {
        return NULL;
    }
    char *copy = bare_request_alloc(request, value.len + 1);
    if (copy && value.len) {
        memcpy(copy, value.data, value.len);
    }
    return copy;
}

bool bare_request_target(bare_request *request, const char *target)
{
    size_t len = target ? strnlen(target, BARE_LIMIT_TARGET + 1) : 0;
    if (!len || len > BARE_LIMIT_TARGET || target[0] != '/' || target[1] == '/') {
        return false;
    }
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)target[i];
        if (c <= 32 || c >= 127 || c == '#' || c == '\\') {
            return false;
        }
    }
    const char *query = strchr(target, '?');
    size_t path_len = query ? (size_t)(query - target) : len;
    char *path = bare_copy(request, (bare_str){target, path_len});
    if (!path) {
        return false;
    }
    request->path = (bare_str){path, path_len};
    if (query) {
        char *copy = bare_copy(request, view(query + 1));
        if (!copy) {
            return false;
        }
        request->query = view(copy);
    }
    return true;
}

bool bare_valid_header(const char *name, const char *value)
{
    if (!name || !*name || !value) {
        return false;
    }
    for (const unsigned char *p = (const unsigned char *)name; *p; ++p) {
        if (*p >= 127 || (!isalnum(*p) && !strchr("!#$%&'*+-.^_`|~", *p))) {
            return false;
        }
    }
    for (const unsigned char *p = (const unsigned char *)value; *p; ++p) {
        if ((*p < 32 && *p != '\t') || *p == 127) {
            return false;
        }
    }
    return true;
}

bool bare_add_request_header(bare_request *request, const char *name, const char *value)
{
    if (request->header_count == BARE_LIMIT_HEADERS || !bare_valid_header(name, value)) {
        return false;
    }
    if (!strcasecmp(name, "Host") || !strcasecmp(name, "Origin") ||
        !strcasecmp(name, "Authorization") || !strcasecmp(name, "Content-Type") ||
        !strcasecmp(name, "Cookie")) {
        if (bare_request_header(request, name).data) {
            return false;
        }
    }
    char *key = bare_copy(request, view(name));
    char *data = bare_copy(request, view(value));
    if (!key || !data) {
        return false;
    }
    request->headers[request->header_count++] = (bare_header){key, data};
    return true;
}

bare_str bare_request_header(const bare_request *request, const char *name)
{
    for (size_t i = 0; i < request->header_count; ++i) {
        if (!strcasecmp(name, request->headers[i].name)) {
            return view(request->headers[i].value);
        }
    }
    return (bare_str){0};
}

bare_str bare_request_cookie(const bare_request *request, const char *name)
{
    const char *cookie = bare_request_header(request, "Cookie").data;
    size_t size = strlen(name);
    bare_str found = {0};
    while (cookie && *cookie) {
        cookie += strspn(cookie, " \t;");
        const char *end = strchr(cookie, ';');
        size_t len = end ? (size_t)(end - cookie) : strlen(cookie);
        if (len > size && cookie[size] == '=' && !memcmp(cookie, name, size)) {
            if (found.data) {
                return (bare_str){0};
            }
            found = (bare_str){cookie + size + 1, len - size - 1};
        }
        cookie = end;
    }
    return found;
}

static const char *segment_end(const char *start)
{
    return start + strcspn(start, "/");
}

static bool simple_segment(const char *start, size_t len)
{
    if (!len || (len == 1 && *start == '.') || (len == 2 && !memcmp(start, "..", 2))) {
        return false;
    }
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)start[i];
        if (!(c < 127 && (isalnum(c) || strchr("-_.~", c)))) {
            return false;
        }
    }
    return true;
}

static bool placeholder(const char *start)
{
    return *start == '{';
}

static bool route_pattern(const char *path)
{
    if (!path || path[0] != '/' || strlen(path) > BARE_LIMIT_TARGET) {
        return false;
    }
    if (!path[1]) {
        return true;
    }
    bare_str params[BARE_LIMIT_PARAMS];
    size_t count = 0;
    for (const char *start = path + 1; ; ) {
        const char *end = segment_end(start);
        size_t len = (size_t)(end - start);
        if (placeholder(start)) {
            if (len < 3 || end[-1] != '}' || !simple_segment(start + 1, len - 2) ||
                count == BARE_LIMIT_PARAMS) {
                return false;
            }
            for (size_t i = 0; i < count; ++i) {
                if (params[i].len == len - 2 && !memcmp(params[i].data, start + 1, len - 2)) {
                    return false;
                }
            }
            params[count++] = (bare_str){start + 1, len - 2};
        } else if (!simple_segment(start, len)) {
            return false;
        }
        if (!*end) {
            return true;
        }
        start = end + 1;
    }
}

static bool match(const char *pattern, const char *path, bool overlap, bare_str *parameters)
{
    if (!pattern[1] || !path[1]) {
        return pattern[1] == path[1];
    }
    ++pattern;
    ++path;
    size_t index = 0;
    for (;;) {
        const char *p_end = segment_end(pattern);
        const char *s_end = segment_end(path);
        size_t p_len = (size_t)(p_end - pattern);
        size_t s_len = (size_t)(s_end - path);
        if (placeholder(pattern) || (overlap && placeholder(path))) {
            if (!overlap && !simple_segment(path, s_len)) {
                return false;
            }
            if (parameters && placeholder(pattern)) {
                parameters[index++] = (bare_str){path, s_len};
            }
        } else if (p_len != s_len || memcmp(pattern, path, p_len)) {
            return false;
        }
        if (!*p_end || !*s_end) {
            return *p_end == *s_end;
        }
        pattern = p_end + 1;
        path = s_end + 1;
    }
}

const char *bare_method_name(bare_method method)
{
    static const char *const names[] = {"", "GET", "POST", "PUT", "PATCH", "DELETE"};
    return (unsigned)method < sizeof(names) / sizeof(*names) ? names[method] : "";
}

bare_status bare_app_check(const bare_app *app)
{
    if (!app || !app->routes || !app->route_count || app->route_count > 4096) {
        return BARE_INVALID;
    }
    for (size_t i = 0; i < app->route_count; ++i) {
        const bare_route *route = &app->routes[i];
        if (!*bare_method_name(route->method) || !route_pattern(route->path) || !route->handler ||
            route->access < BARE_PUBLIC || route->access > BARE_WORKSPACE_MEMBER ||
            (route->access != BARE_PUBLIC && !app->authorize) ||
            (route->api && (!route->input || !route->output))) {
            return BARE_INVALID;
        }
        for (size_t previous = 0; previous < i; ++previous) {
            const bare_route *other = &app->routes[previous];
            if (route->method == other->method && match(route->path, other->path, true, NULL)) {
                return BARE_CONFLICT;
            }
        }
    }
    return BARE_OK;
}

bare_str bare_request_param(const bare_request *request, const char *name)
{
    if (!request->route) {
        return (bare_str){0};
    }
    size_t index = 0;
    size_t len = strlen(name);
    const char *path = request->route->path;
    for (const char *next = strchr(path, '{'); next; next = strchr(next + 1, '{')) {
        const char *end = strchr(next, '}');
        if ((size_t)(end - next - 1) == len && !memcmp(next + 1, name, len)) {
            return request->params[index];
        }
        ++index;
    }
    return (bare_str){0};
}

void *bare_request_app_context(const bare_request *r) { return r->app->context; }
const bare_route *bare_request_route(const bare_request *r) { return r->route; }
bare_method bare_request_method(const bare_request *r) { return r->method; }
bare_str bare_request_path(const bare_request *r) { return r->path; }
bare_str bare_request_query(const bare_request *r) { return r->query; }
bare_str bare_request_body(const bare_request *r) { return r->body; }
uint64_t bare_request_id(const bare_request *r) { return r->id; }
void bare_request_set_actor(bare_request *r, const void *actor) { r->actor = actor; }
const void *bare_request_actor(const bare_request *r) { return r->actor; }
void bare_request_set_local(bare_request *r, void *local) { r->local = local; }
void *bare_request_local(const bare_request *r) { return r->local; }

unsigned bare_request_remaining_ms(const bare_request *request)
{
    if (atomic_load(&request->cancelled)) {
        return 0;
    }
    if (!request->deadline) {
        return UINT_MAX;
    }
    uint64_t now = bare_now_ms();
    return now < request->deadline ? (unsigned)(request->deadline - now) : 0;
}

bool bare_request_cancelled(const bare_request *request)
{
    return bare_request_remaining_ms(request) == 0;
}

int bare_status_http(bare_status status)
{
    static const int codes[] = {200, 422, 401, 403, 404, 409, 413, 503, 504, 503, 500, 500, 500};
    return (unsigned)status < sizeof(codes) / sizeof(*codes) ? codes[status] : 500;
}

bare_response *bare_reply(bare_request *request, int code, const char *type, bare_str body)
{
    if (code < 200 || code > 599 || !bare_valid_header("Content-Type", type) ||
        body.len > request->max_response) {
        return NULL;
    }
    bare_response *response = bare_request_alloc(request, sizeof(*response));
    char *content_type = bare_copy(request, view(type));
    char *copy = bare_copy(request, body);
    if (!response || !content_type || !copy) {
        return NULL;
    }
    *response = (bare_response){.code = code, .content_type = content_type,
                               .body = {copy, body.len}, .request = request};
    return response;
}

bare_response *bare_error(bare_request *request, bare_status status)
{
    int code = bare_status_http(status);
    char message[80];
    int size = snprintf(message, sizeof(message), "{\"error\":{\"status\":%d}}\n", code);
    return bare_reply(request, code, "application/json", (bare_str){message, (size_t)size});
}

bare_status bare_response_header(bare_response *response, const char *name, const char *value)
{
    if (!response || !bare_valid_header(name, value) ||
        response->header_count == BARE_LIMIT_RESPONSE_HEADERS ||
        strlen(name) > 128 || strlen(value) > 4096 ||
        !strcasecmp(name, "Content-Length") || !strcasecmp(name, "Transfer-Encoding") ||
        !strcasecmp(name, "Connection") || !strcasecmp(name, "Content-Type") ||
        !strcasecmp(name, "X-Request-Id") ||
        (!strcasecmp(name, "Cache-Control") &&
         (response->request->actor ||
          (response->request->route && response->request->route->access != BARE_PUBLIC)))) {
        return BARE_INVALID;
    }
    char *key = bare_copy(response->request, view(name));
    char *data = bare_copy(response->request, view(value));
    if (!key || !data) {
        return BARE_INTERNAL;
    }
    response->headers[response->header_count++] = (bare_header){key, data};
    return BARE_OK;
}

bare_response *bare_redirect(bare_request *request, const char *path)
{
    if (!path || path[0] != '/' || path[1] == '/' || strchr(path, '\\')) {
        return NULL;
    }
    bare_response *response = bare_reply(request, 303, "text/plain", BARE_STR(""));
    return bare_response_header(response, "Location", path) == BARE_OK ? response : NULL;
}

bare_status bare_response_cookie(bare_response *response, const char *name, const char *value,
                                 unsigned max_age, bool secure)
{
    if (!bare_valid_header(name, value) || strspn(value, "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz-_.") != strlen(value)) {
        return BARE_INVALID;
    }
    char cookie[1024];
    int size = snprintf(cookie, sizeof(cookie), "%s=%s; Path=/; HttpOnly; SameSite=Lax; Max-Age=%u%s",
                        name, value, max_age, secure ? "; Secure" : "");
    return size < 0 || (size_t)size >= sizeof(cookie)
        ? BARE_TOO_LARGE : bare_response_header(response, "Set-Cookie", cookie);
}

bare_response *bare_stream(bare_request *request, const char *type, unsigned tick_ms,
                           bare_stream_next next, bare_stream_close close, void *context)
{
    if (!next || tick_ms < 10) {
        return NULL;
    }
    bare_response *response = bare_reply(request, 200, type, BARE_STR(""));
    if (response) {
        response->next = next;
        response->close = close;
        response->stream_context = context;
        response->tick_ms = tick_ms;
    }
    return response;
}

bare_response *bare_dispatch(bare_request *request)
{
    bool path_found = false;
    for (size_t i = 0; i < request->app->route_count; ++i) {
        const bare_route *route = &request->app->routes[i];
        if (match(route->path, request->path.data, false, request->params)) {
            if (route->method == request->method) {
                request->route = route;
                break;
            }
            path_found = true;
        }
    }
    if (!request->route) {
        return path_found
            ? bare_reply(request, 405, "application/json", BARE_STR("{\"error\":{\"status\":405}}\n"))
            : bare_error(request, BARE_NOT_FOUND);
    }
    if (bare_request_cancelled(request)) {
        return bare_error(request, BARE_DEADLINE);
    }
    bare_status status = request->app->before ? request->app->before(request) : BARE_OK;
    if (status == BARE_OK && request->route->access != BARE_PUBLIC) {
        status = request->app->authorize(request, request->route->access);
    }
    if (status != BARE_OK) {
        if (request->app->on_error) {
            bare_response *response = request->app->on_error(request, status);
            if (response) return response;
        }
        return bare_error(request, status);
    }
    bare_response *response = request->route->handler(request);
    return response ? response : bare_error(request, BARE_INTERNAL);
}

bare_status bare_test_request(const bare_app *app, const bare_test_input *input,
                              bare_test_response *out)
{
    if (!out) {
        return BARE_INVALID;
    }
    *out = (bare_test_response){0};
    if (!input || input->header_count > BARE_LIMIT_HEADERS || bare_app_check(app) != BARE_OK) {
        return BARE_INVALID;
    }
    bare_request *request = malloc(sizeof(*request));
    if (!request) {
        return BARE_INTERNAL;
    }
    bare_request_init(request, app, input->method, 1024 * 1024);
    out->owned = request;
    bool valid = bare_request_target(request, input->target);
    for (size_t i = 0; valid && i < input->header_count; ++i) {
        valid = bare_add_request_header(request, input->headers[i].name, input->headers[i].value);
    }
    char *body = bare_copy(request, input->body);
    if (!valid || !body) {
        bare_test_response_destroy(out);
        return BARE_BAD_INPUT;
    }
    request->body = (bare_str){body, input->body.len};
    request->response = bare_dispatch(request);
    if (!request->response) {
        bare_test_response_destroy(out);
        return BARE_INTERNAL;
    }
    out->code = request->response->code;
    out->body = request->response->body;
    return BARE_OK;
}

bare_str bare_test_header(const bare_test_response *out, const char *name)
{
    const bare_request *request = out->owned;
    if (request && request->response) {
        for (size_t i = 0; i < request->response->header_count; ++i) {
            const bare_header *header = &request->response->headers[i];
            if (!strcasecmp(name, header->name)) {
                return view(header->value);
            }
        }
    }
    return (bare_str){0};
}

void bare_test_response_destroy(bare_test_response *out)
{
    bare_request *request = out->owned;
    if (request) {
        if (request->response && request->response->close) {
            request->response->close(request->response->stream_context);
        }
        bare_request_clear(request);
        free(request);
    }
    *out = (bare_test_response){0};
}
