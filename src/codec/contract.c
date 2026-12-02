#include "bare_contract.h"
#include "internal.h"

#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <yyjson.h>

#define MAX_FIELDS 64

static bool equal(bare_str value, const char *text)
{
    return value.data && strlen(text) == value.len && !memcmp(value.data, text, value.len);
}

static size_t field_size(bare_field_type type)
{
    switch (type) {
    case BARE_FIELD_TEXT: return sizeof(bare_str);
    case BARE_FIELD_I64: return sizeof(int64_t);
    case BARE_FIELD_BOOL: return sizeof(bool);
    }
    return 0;
}

static bool valid_spec(const bare_contract *contract, bool output)
{
    if (!contract || !contract->name || !contract->source || !contract->size ||
        contract->count > MAX_FIELDS || (contract->count && !contract->fields)) return false;
    for (size_t i = 0; i < contract->count; ++i) {
        const bare_field *field = &contract->fields[i];
        size_t size = field_size(field->type);
        if (!field->name || !size || size > contract->size || field->offset > contract->size - size ||
            (field->presence_offset != SIZE_MAX && field->presence_offset >= contract->size) ||
            (output ? field->source != BARE_OUTPUT_FIELD :
             (unsigned)field->source > BARE_BODY_FIELD)) return false;
    }
    return true;
}

static bool utf8(bare_str text)
{
    if (text.len && !text.data) return false;
    size_t i = 0;
    while (i < text.len) {
        unsigned char first = (unsigned char)text.data[i++];
        if (!first) return false;
        if (first < 128) continue;
        unsigned extra = first >= 0xf0 ? 3 : first >= 0xe0 ? 2 : 1;
        if (first < 0xc2 || first > 0xf4 || extra > text.len - i) return false;
        unsigned char second = (unsigned char)text.data[i];
        if ((first == 0xe0 && second < 0xa0) || (first == 0xed && second >= 0xa0) ||
            (first == 0xf0 && second < 0x90) || (first == 0xf4 && second >= 0x90)) return false;
        while (extra--) {
            if (((unsigned char)text.data[i++] & 0xc0) != 0x80) return false;
        }
    }
    return true;
}

static const bare_field *find_field(const bare_contract *contract, bare_field_source source,
                                    bare_str name, size_t *index)
{
    for (size_t i = 0; i < contract->count; ++i) {
        const bare_field *field = &contract->fields[i];
        if (field->source == source && equal(name, field->name)) {
            *index = i;
            return field;
        }
    }
    return NULL;
}

typedef struct {
    bare_request *request;
    const bare_contract *contract;
    char *output;
    bool seen[MAX_FIELDS];
} binding;

static bare_status assign(binding *bind, const bare_field *field, size_t index,
                          bare_str text, yyjson_val *json)
{
    if (bind->seen[index]) return BARE_BAD_INPUT;
    char *slot = bind->output + field->offset;
    if (field->type == BARE_FIELD_TEXT) {
        if (json) {
            if (!yyjson_is_str(json)) return BARE_BAD_INPUT;
            text = (bare_str){yyjson_get_str(json), yyjson_get_len(json)};
        }
        if (text.len > field->max_bytes || !utf8(text)) return BARE_BAD_INPUT;
        char *copy = bare_copy(bind->request, text);
        if (!copy) return BARE_INTERNAL;
        bare_str value = {copy, text.len};
        memcpy(slot, &value, sizeof(value));
    } else if (field->type == BARE_FIELD_I64) {
        int64_t value;
        if (json) {
            if (!yyjson_is_int(json) || (yyjson_is_uint(json) && yyjson_get_uint(json) > INT64_MAX))
                return BARE_BAD_INPUT;
            value = yyjson_get_sint(json);
        } else {
            if (!text.len || text.len > 20) return BARE_BAD_INPUT;
            char bytes[21];
            memcpy(bytes, text.data, text.len);
            bytes[text.len] = '\0';
            size_t start = bytes[0] == '-' ? 1 : 0;
            if (start == text.len || strspn(bytes + start, "0123456789") != text.len - start)
                return BARE_BAD_INPUT;
            errno = 0;
            value = strtoll(bytes, NULL, 10);
            if (errno == ERANGE) return BARE_BAD_INPUT;
        }
        memcpy(slot, &value, sizeof(value));
    } else {
        bool value;
        if (json) {
            if (!yyjson_is_bool(json)) return BARE_BAD_INPUT;
            value = yyjson_get_bool(json);
        } else {
            value = equal(text, "true") || equal(text, "1");
            if (!value && !equal(text, "false") && !equal(text, "0")) return BARE_BAD_INPUT;
        }
        memcpy(slot, &value, sizeof(value));
    }
    bind->seen[index] = true;
    if (field->presence_offset != SIZE_MAX) {
        bool present = true;
        memcpy(bind->output + field->presence_offset, &present, sizeof(present));
    }
    return BARE_OK;
}

static int hex(unsigned char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static bool decode(bare_str input, char *output, size_t *length)
{
    *length = 0;
    for (size_t i = 0; i < input.len; ++i) {
        char c = input.data[i];
        if (c == '%') {
            if (input.len - i < 3) return false;
            int high = hex((unsigned char)input.data[i + 1]);
            int low = hex((unsigned char)input.data[i + 2]);
            if (high < 0 || low < 0) return false;
            c = (char)((high << 4) | low);
            i += 2;
        } else if (c == '+') {
            c = ' ';
        }
        if (!c) return false;
        output[(*length)++] = c;
    }
    output[*length] = '\0';
    return true;
}

static bare_status bind_pairs(binding *bind, bare_field_source source, bare_str input)
{
    if (!input.len) return BARE_OK;
    if (input.len > 64 * 1024) return BARE_TOO_LARGE;
    char *buffer = bare_request_alloc(bind->request, input.len + 1);
    if (!buffer) return BARE_INTERNAL;
    while (input.len) {
        const char *separator = memchr(input.data, '&', input.len);
        size_t pair = separator ? (size_t)(separator - input.data) : input.len;
        const char *assignment = memchr(input.data, '=', pair);
        if (!assignment || assignment == input.data) return BARE_BAD_INPUT;
        size_t name_len = (size_t)(assignment - input.data);
        size_t decoded;
        if (!decode((bare_str){input.data, name_len}, buffer, &decoded)) return BARE_BAD_INPUT;
        size_t index = 0;
        const bare_field *field = find_field(bind->contract, source, (bare_str){buffer, decoded}, &index);
        if (!field || !decode((bare_str){assignment + 1, pair - name_len - 1}, buffer, &decoded))
            return BARE_BAD_INPUT;
        bare_status status = assign(bind, field, index, (bare_str){buffer, decoded}, NULL);
        if (status != BARE_OK) return status;
        if (!separator) break;
        input.len -= pair + 1;
        input.data = separator + 1;
        if (!input.len) return BARE_BAD_INPUT;
    }
    return BARE_OK;
}

/* Typed JSON inputs are objects of scalar fields. Reject nested containers
 * before constructing a document, including in undeclared fields. */
static bool flat_json(bare_str input)
{
    bool string = false, escaped = false, object = false;
    for (size_t i = 0; i < input.len; ++i) {
        char c = input.data[i];
        if (string) {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') string = false;
        } else if (c == '"') {
            string = true;
        } else if (c == '{') {
            if (object) return false;
            object = true;
        } else if (c == '[') {
            return false;
        }
    }
    return object && !string;
}

static bare_status bind_json(binding *bind, bare_str input)
{
    if (input.len > 64 * 1024) return BARE_TOO_LARGE;
    if (!flat_json(input)) return BARE_BAD_INPUT;
    yyjson_doc *doc = yyjson_read(input.data, input.len, 0);
    if (!doc) return BARE_BAD_INPUT;
    yyjson_val *root = yyjson_doc_get_root(doc);
    bare_status status = yyjson_is_obj(root) ? BARE_OK : BARE_BAD_INPUT;
    yyjson_obj_iter iter = yyjson_obj_iter_with(root);
    yyjson_val *key;
    while (status == BARE_OK && (key = yyjson_obj_iter_next(&iter))) {
        size_t index = 0;
        bare_str name = {yyjson_get_str(key), yyjson_get_len(key)};
        const bare_field *field = find_field(bind->contract, BARE_BODY_FIELD, name, &index);
        status = field ? assign(bind, field, index, (bare_str){0}, yyjson_obj_iter_get_val(key))
                       : BARE_BAD_INPUT;
    }
    yyjson_doc_free(doc);
    return status;
}

static bool content_type(bare_str header, const char *type)
{
    size_t length = strlen(type);
    return header.len >= length && !strncasecmp(header.data, type, length) &&
           (header.len == length || header.data[length] == ';');
}

bare_status bare_bind(bare_request *request, const bare_contract *contract, void *output)
{
    if (!request || !output || !valid_spec(contract, false)) return BARE_INVALID;
    memset(output, 0, contract->size);
    binding bind = {.request = request, .contract = contract, .output = output};
    bare_status status = bind_pairs(&bind, BARE_QUERY_FIELD, bare_request_query(request));
    for (size_t i = 0; status == BARE_OK && i < contract->count; ++i) {
        const bare_field *field = &contract->fields[i];
        if (field->source == BARE_PATH_FIELD) {
            bare_str value = bare_request_param(request, field->name);
            if (value.data) status = assign(&bind, field, i, value, NULL);
        }
    }
    bare_str body = bare_request_body(request);
    if (status == BARE_OK && body.len) {
        bare_str type = bare_request_header(request, "Content-Type");
        if (content_type(type, "application/json")) status = bind_json(&bind, body);
        else if ((!request->route || !request->route->api) &&
                 content_type(type, "application/x-www-form-urlencoded"))
            status = bind_pairs(&bind, BARE_BODY_FIELD, body);
        else status = BARE_BAD_INPUT;
    }
    for (size_t i = 0; status == BARE_OK && i < contract->count; ++i) {
        if (contract->fields[i].presence_offset == SIZE_MAX && !bind.seen[i]) status = BARE_BAD_INPUT;
    }
    return status;
}

static bool object_add(yyjson_mut_doc *doc, yyjson_mut_val *object, const char *key,
                       yyjson_mut_val *value)
{
    return yyjson_mut_obj_add_val(doc, object, key, value);
}

static yyjson_mut_val *model_json(yyjson_mut_doc *doc, const bare_contract *contract,
                                 const char *model)
{
    yyjson_mut_val *object = yyjson_mut_obj(doc);
    if (!object) return NULL;
    for (size_t i = 0; i < contract->count; ++i) {
        const bare_field *field = &contract->fields[i];
        if (field->presence_offset != SIZE_MAX) {
            bool present;
            memcpy(&present, model + field->presence_offset, sizeof(present));
            if (!present) continue;
        }
        const char *slot = model + field->offset;
        yyjson_mut_val *value = NULL;
        if (field->type == BARE_FIELD_TEXT) {
            bare_str text;
            memcpy(&text, slot, sizeof(text));
            if (text.len > field->max_bytes || !utf8(text)) return NULL;
            value = yyjson_mut_strn(doc, text.data ? text.data : "", text.len);
        } else if (field->type == BARE_FIELD_I64) {
            int64_t number;
            memcpy(&number, slot, sizeof(number));
            value = yyjson_mut_sint(doc, number);
        } else {
            bool boolean;
            memcpy(&boolean, slot, sizeof(boolean));
            value = yyjson_mut_bool(doc, boolean);
        }
        if (!value || !object_add(doc, object, field->name, value)) return NULL;
    }
    return object;
}

static bare_response *render(bare_request *request, const bare_contract *contract,
                             const void *models, size_t count, bool many)
{
    if (!valid_spec(contract, true) || count > 1000 || (count && !models) ||
        contract->size > SIZE_MAX / (count ? count : 1)) return bare_error(request, BARE_INTERNAL);
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) return bare_error(request, BARE_INTERNAL);
    yyjson_mut_val *root = many ? yyjson_mut_arr(doc) : model_json(doc, contract, models);
    bool ok = root != NULL;
    for (size_t i = 0; ok && many && i < count; ++i) {
        yyjson_mut_val *item = model_json(doc, contract, (const char *)models + i * contract->size);
        ok = item && yyjson_mut_arr_append(root, item);
    }
    size_t len = 0;
    yyjson_mut_doc_set_root(doc, root);
    char *json = ok ? yyjson_mut_write(doc, 0, &len) : NULL;
    bare_response *response = json ? bare_reply(request, 200, "application/json", (bare_str){json, len}) : NULL;
    free(json);
    yyjson_mut_doc_free(doc);
    return response ? response : bare_error(request, BARE_INTERNAL);
}

bare_response *bare_json(bare_request *request, const bare_contract *contract, const void *model)
{
    return render(request, contract, model, 1, false);
}

bare_response *bare_json_list(bare_request *request, const bare_contract *contract, const void *models,
                              size_t count)
{
    return render(request, contract, models, count, true);
}

static const char *access_name(bare_access access)
{
    static const char *const names[] = {"", "public", "session", "bearer", "workspace"};
    return names[access];
}

static yyjson_mut_val *schema_field(yyjson_mut_doc *doc, const bare_field *field)
{
    static const char *const names[] = {"string", "integer", "boolean"};
    yyjson_mut_val *value = yyjson_mut_obj(doc);
    if (!yyjson_mut_obj_add_str(doc, value, "type", names[field->type])) return NULL;
    if (field->type == BARE_FIELD_TEXT &&
        !yyjson_mut_obj_add_uint(doc, value, "x-max-bytes", field->max_bytes)) return NULL;
    if (field->type == BARE_FIELD_I64 &&
        !yyjson_mut_obj_add_str(doc, value, "format", "int64")) return NULL;
    return value;
}

static yyjson_mut_val *schema_object(yyjson_mut_doc *doc, const bare_contract *contract,
                                     bare_field_source source)
{
    yyjson_mut_val *object = yyjson_mut_obj(doc);
    yyjson_mut_val *fields = yyjson_mut_obj(doc);
    yyjson_mut_val *required = yyjson_mut_arr(doc);
    if (!object_add(doc, object, "properties", fields) || !required ||
        !yyjson_mut_obj_add_str(doc, object, "type", "object") ||
        !yyjson_mut_obj_add_str(doc, object, "title", contract->name) ||
        !yyjson_mut_obj_add_bool(doc, object, "additionalProperties", false)) return NULL;
    for (size_t i = 0; i < contract->count; ++i) {
        const bare_field *field = &contract->fields[i];
        if (field->source != source) continue;
        if (!object_add(doc, fields, field->name, schema_field(doc, field))) return NULL;
        if (field->presence_offset == SIZE_MAX && !yyjson_mut_arr_add_str(doc, required, field->name))
            return NULL;
    }
    if (yyjson_mut_arr_size(required) && !object_add(doc, object, "required", required)) return NULL;
    return object;
}

static yyjson_mut_val *object_child(yyjson_mut_doc *doc, yyjson_mut_val *parent, const char *key)
{
    yyjson_mut_val *child = yyjson_mut_obj(doc);
    return object_add(doc, parent, key, child) ? child : NULL;
}

static bool binary_content(yyjson_mut_doc *doc, yyjson_mut_val *parent)
{
    yyjson_mut_val *content = object_child(doc, parent, "content");
    yyjson_mut_val *binary = object_child(doc, content, "application/octet-stream");
    return binary != NULL;
}

static bool binary_responses(yyjson_mut_doc *doc, yyjson_mut_val *responses, yyjson_mut_val *success)
{
    yyjson_mut_val *partial = object_child(doc, responses, "206");
    return binary_content(doc, success) && binary_content(doc, partial) &&
        yyjson_mut_obj_add_str(doc, partial, "description", "Partial content") &&
        yyjson_mut_obj_add_str(doc, object_child(doc, responses, "304"), "description", "Not modified") &&
        yyjson_mut_obj_add_str(doc, object_child(doc, responses, "416"), "description", "Range not satisfiable");
}

static bool json_response(yyjson_mut_doc *doc, yyjson_mut_val *success, const bare_route *route)
{
    yyjson_mut_val *content = object_child(doc, success, "content");
    yyjson_mut_val *json = object_child(doc, content, "application/json");
    yyjson_mut_val *schema = schema_object(doc, route->output, BARE_OUTPUT_FIELD);
    if (route->output_many) {
        yyjson_mut_val *array = yyjson_mut_obj(doc);
        if (!yyjson_mut_obj_add_str(doc, array, "type", "array") ||
            !object_add(doc, array, "items", schema)) return false;
        schema = array;
    }
    return object_add(doc, json, "schema", schema);
}

static bool error_response(yyjson_mut_doc *doc, yyjson_mut_val *root)
{
    yyjson_mut_val *content = object_child(doc, root, "content");
    yyjson_mut_val *json = object_child(doc, content, "application/json");
    yyjson_mut_val *schema = object_child(doc, json, "schema");
    return yyjson_mut_obj_add_str(doc, root, "description", "HTTP error") &&
        yyjson_mut_obj_add_str(doc, schema, "$ref", "#/components/schemas/BareError");
}

static bool error_schema(yyjson_mut_doc *doc, yyjson_mut_val *components)
{
    yyjson_mut_val *schemas = object_child(doc, components, "schemas");
    yyjson_mut_val *error = object_child(doc, schemas, "BareError");
    yyjson_mut_val *details = object_child(doc, object_child(doc, error, "properties"), "error");
    yyjson_mut_val *status = object_child(doc, object_child(doc, details, "properties"), "status");
    yyjson_mut_val *outer_required = yyjson_mut_arr(doc);
    yyjson_mut_val *inner_required = yyjson_mut_arr(doc);
    return yyjson_mut_obj_add_str(doc, error, "type", "object") &&
        yyjson_mut_arr_add_str(doc, outer_required, "error") && object_add(doc, error, "required", outer_required) &&
        yyjson_mut_obj_add_str(doc, details, "type", "object") &&
        yyjson_mut_arr_add_str(doc, inner_required, "status") && object_add(doc, details, "required", inner_required) &&
        yyjson_mut_obj_add_str(doc, status, "type", "integer");
}

static yyjson_mut_val *operation_schema(yyjson_mut_doc *doc, const bare_route *route)
{
    if (!valid_spec(route->input, false) || (!route->binary_output && !valid_spec(route->output, true))) return NULL;
    yyjson_mut_val *op = yyjson_mut_obj(doc);
    yyjson_mut_val *params = yyjson_mut_arr(doc);
    bool body = false, body_required = false;
    for (size_t i = 0; i < route->input->count; ++i) {
        const bare_field *field = &route->input->fields[i];
        bool required = field->presence_offset == SIZE_MAX || field->source == BARE_PATH_FIELD;
        if (field->source == BARE_BODY_FIELD) {
            body = true;
            body_required = body_required || required;
            continue;
        }
        yyjson_mut_val *param = yyjson_mut_obj(doc);
        if (!yyjson_mut_obj_add_str(doc, param, "name", field->name) ||
            !yyjson_mut_obj_add_str(doc, param, "in", field->source == BARE_PATH_FIELD ? "path" : "query") ||
            !yyjson_mut_obj_add_bool(doc, param, "required", required) ||
            !object_add(doc, param, "schema", schema_field(doc, field)) ||
            !yyjson_mut_arr_append(params, param)) return NULL;
    }
    if (yyjson_mut_arr_size(params) && !object_add(doc, op, "parameters", params)) return NULL;
    if (!yyjson_mut_obj_add_str(doc, op, "x-bare-access", access_name(route->access))) return NULL;
    if (route->access != BARE_PUBLIC) {
        yyjson_mut_val *security = yyjson_mut_arr(doc);
        yyjson_mut_val *scheme = yyjson_mut_obj(doc);
        const char *name = route->access == BARE_API_TOKEN ? "bearer" : "session";
        if (!object_add(doc, scheme, name, yyjson_mut_arr(doc)) ||
            !yyjson_mut_arr_append(security, scheme) || !object_add(doc, op, "security", security)) return NULL;
    }
    if (route->spool_body) {
        yyjson_mut_val *request_body = object_child(doc, op, "requestBody");
        if (body || !yyjson_mut_obj_add_bool(doc, request_body, "required", true) ||
            !binary_content(doc, request_body)) return NULL;
    } else if (body) {
        yyjson_mut_val *request_body = object_child(doc, op, "requestBody");
        yyjson_mut_val *input_content = object_child(doc, request_body, "content");
        yyjson_mut_val *input_json = object_child(doc, input_content, "application/json");
        if (!yyjson_mut_obj_add_bool(doc, request_body, "required", body_required) ||
            !object_add(doc, input_json, "schema", schema_object(doc, route->input, BARE_BODY_FIELD)))
            return NULL;
    }
    yyjson_mut_val *responses = object_child(doc, op, "responses");
    yyjson_mut_val *success = object_child(doc, responses, "200");
    yyjson_mut_val *error = object_child(doc, responses, "default");
    if (!yyjson_mut_obj_add_str(doc, success, "description", "Success") ||
        !(route->binary_output ? binary_responses(doc, responses, success) : json_response(doc, success, route)) ||
        !error_response(doc, error)) return NULL;
    return op;
}

char *bare_openapi(const bare_app *app, const char *title, size_t *length)
{
    if (!title || bare_app_check(app) != BARE_OK) return NULL;
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) return NULL;
    yyjson_mut_val *root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_val *info = object_child(doc, root, "info");
    yyjson_mut_val *paths = object_child(doc, root, "paths");
    yyjson_mut_val *components = object_child(doc, root, "components");
    yyjson_mut_val *schemes = object_child(doc, components, "securitySchemes");
    yyjson_mut_val *bearer = object_child(doc, schemes, "bearer");
    yyjson_mut_val *session = object_child(doc, schemes, "session");
    bool ok = paths && yyjson_mut_obj_add_str(doc, root, "openapi", "3.1.0") &&
        yyjson_mut_obj_add_str(doc, info, "title", title) &&
        yyjson_mut_obj_add_str(doc, info, "version", BARE_VERSION) &&
        yyjson_mut_obj_add_str(doc, bearer, "type", "http") &&
        yyjson_mut_obj_add_str(doc, bearer, "scheme", "bearer") &&
        yyjson_mut_obj_add_str(doc, session, "type", "apiKey") &&
        yyjson_mut_obj_add_str(doc, session, "in", "cookie") &&
        yyjson_mut_obj_add_str(doc, session, "name", "bare_session") && error_schema(doc, components);
    for (size_t i = 0; ok && i < app->route_count; ++i) {
        const bare_route *route = &app->routes[i];
        if (!route->api) continue;
        static const char *const methods[] = {"", "get", "post", "put", "patch", "delete", "head", "options"};
        yyjson_mut_val *path = yyjson_mut_obj_get(paths, route->path);
        if (!path) path = object_child(doc, paths, route->path);
        ok = object_add(doc, path, methods[route->method], operation_schema(doc, route));
    }
    char *output = ok ? yyjson_mut_write(doc, YYJSON_WRITE_PRETTY, length) : NULL;
    yyjson_mut_doc_free(doc);
    return output;
}

char *bare_explain_route(const bare_app *app, bare_method method, const char *path, size_t *length)
{
    if (!path || bare_app_check(app) != BARE_OK) return NULL;
    for (size_t i = 0; i < app->route_count; ++i) {
        const bare_route *route = &app->routes[i];
        if (route->method != method || strcmp(route->path, path)) continue;
        yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
        if (!doc) return NULL;
        yyjson_mut_val *root = yyjson_mut_obj(doc);
        yyjson_mut_doc_set_root(doc, root);
        bool ok = yyjson_mut_obj_add_str(doc, root, "method", bare_method_name(method)) &&
            yyjson_mut_obj_add_str(doc, root, "path", path) &&
            yyjson_mut_obj_add_str(doc, root, "access", access_name(route->access)) &&
            yyjson_mut_obj_add_bool(doc, root, "api", route->api) &&
            yyjson_mut_obj_add_str(doc, root, "source", route->source ? route->source : "");
        if (ok && route->input)
            ok = yyjson_mut_obj_add_str(doc, root, "input", route->input->name) &&
                 yyjson_mut_obj_add_str(doc, root, "input_source", route->input->source);
        if (ok && route->output)
            ok = yyjson_mut_obj_add_str(doc, root, "output", route->output->name) &&
                 yyjson_mut_obj_add_str(doc, root, "output_source", route->output->source);
        if (ok && route->spool_body)
            ok = yyjson_mut_obj_add_str(doc, root, "body_content_type", "application/octet-stream");
        if (ok && route->binary_output)
            ok = yyjson_mut_obj_add_str(doc, root, "response_content_type", "application/octet-stream");
        char *output = ok ? yyjson_mut_write(doc, YYJSON_WRITE_PRETTY, length) : NULL;
        yyjson_mut_doc_free(doc);
        return output;
    }
    return NULL;
}

const char *bare_json_version(void)
{
    return YYJSON_VERSION_STRING;
}
