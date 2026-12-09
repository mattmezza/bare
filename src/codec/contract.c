#include "bare_contract.h"
#include "internal.h"
#include "http/form.h"
#include "validation.h"

#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <yyjson.h>

static bool equal(bare_str value, const char *text)
{
    return value.data && strlen(text) == value.len && !memcmp(value.data, text, value.len);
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

enum { BARE_JSON_DEPTH = 16, BARE_ARRAY_BYTES = 1024 * 1024 };

typedef struct {
    bare_request *request;
    const bare_contract *contract;
    char *output;
    bare_validation *errors;
    bool seen[BARE_CONTRACT_FIELDS];
    bool invalid;
    unsigned unreliable_sources;
    size_t issues;
    size_t array_bytes; /* Remaining request memory for array items. */
} binding;

static bare_status rejected(binding *bind, const bare_field *field, bare_field_source source,
                            bare_validation_code code)
{
    bare_validation_add(bind->errors, field ? bare_field_report_name(field) : NULL, source, code);
    bind->invalid = true;
    ++bind->issues;
    if (code == BARE_FIELD_MALFORMED || code == BARE_FIELD_MEDIA_TYPE)
        bind->unreliable_sources |= 1U << source;
    return BARE_OK;
}

static void set_flag(char *output, size_t offset)
{
    bool value = true;
    memcpy(output + offset, &value, sizeof(value));
}

static bool read_integer(bare_str text, yyjson_val *json, int64_t *value)
{
    if (json) {
        if (!yyjson_is_int(json) || (yyjson_is_uint(json) && yyjson_get_uint(json) > INT64_MAX))
            return false;
        *value = yyjson_get_sint(json);
        return true;
    }
    if (!text.len || text.len > 20) return false;
    char bytes[21];
    memcpy(bytes, text.data, text.len);
    bytes[text.len] = '\0';
    size_t start = bytes[0] == '-' ? 1 : 0;
    if (start == text.len || strspn(bytes + start, "0123456789") != text.len - start)
        return false;
    errno = 0;
    *value = strtoll(bytes, NULL, 10);
    return errno != ERANGE;
}

/* Convert one query, form or JSON scalar into its slot. */
static bare_status bind_scalar(binding *bind, const bare_field *field, bare_field_type type,
                               bare_str text, yyjson_val *json, char *slot)
{
    if (type == BARE_FIELD_TEXT) {
        if (json) {
            if (!yyjson_is_str(json)) return rejected(bind, field, field->source, BARE_FIELD_TYPE);
            text = (bare_str){yyjson_get_str(json), yyjson_get_len(json)};
        }
        bare_validation_code code = bare_check_text(field, text);
        if (code != BARE_VALID) return rejected(bind, field, field->source, code);
        char *copy = bare_copy(bind->request, text);
        if (!copy) return BARE_INTERNAL;
        bare_str value = {copy, text.len};
        memcpy(slot, &value, sizeof(value));
    } else if (type == BARE_FIELD_I64) {
        int64_t value;
        if (!read_integer(text, json, &value))
            return rejected(bind, field, field->source, BARE_FIELD_TYPE);
        bare_validation_code code = bare_check_integer(field, value);
        if (code != BARE_VALID) return rejected(bind, field, field->source, code);
        memcpy(slot, &value, sizeof(value));
    } else {
        bool value;
        if (json) {
            if (!yyjson_is_bool(json)) return rejected(bind, field, field->source, BARE_FIELD_TYPE);
            value = yyjson_get_bool(json);
        } else {
            value = equal(text, "true") || equal(text, "1");
            if (!value && !equal(text, "false") && !equal(text, "0"))
                return rejected(bind, field, field->source, BARE_FIELD_TYPE);
        }
        memcpy(slot, &value, sizeof(value));
    }
    return BARE_OK;
}

static bool reserve(binding *bind, size_t bytes, void **items)
{
    *items = NULL;
    if (!bytes) return true;
    if (bytes > bind->array_bytes) return false;
    bind->array_bytes -= bytes;
    *items = bare_request_alloc(bind->request, bytes);
    return true;
}

static bare_status bind_object(binding *, const bare_contract *, char *output, yyjson_val *,
                               bool *seen, const bare_field *owner);

/* A JSON array stops at its first item with an issue. */
static bare_status bind_array(binding *bind, const bare_field *field, yyjson_val *json, char *slot)
{
    if (!yyjson_is_arr(json)) return rejected(bind, field, field->source, BARE_FIELD_TYPE);
    size_t size = bare_item_size(field);
    bare_list_view list = {NULL, yyjson_arr_size(json)};
    void *items = NULL;
    if (list.count > field->max_items || !reserve(bind, list.count * size, &items)) {
        memcpy(slot, &list, sizeof(list));
        return rejected(bind, field, field->source, BARE_FIELD_TOO_LONG);
    }
    if (list.count && !items) return BARE_INTERNAL;
    list.items = items;
    memcpy(slot, &list, sizeof(list));
    yyjson_arr_iter iter = yyjson_arr_iter_with(json);
    yyjson_val *value;
    for (char *item = items; (value = yyjson_arr_iter_next(&iter)); item += size) {
        size_t issues = bind->issues;
        bare_status status = field->item_type != BARE_FIELD_OBJECT ?
            bind_scalar(bind, field, field->item_type, (bare_str){0}, value, item) :
            yyjson_is_obj(value) ? bind_object(bind, field->object, item, value, NULL, field) :
            rejected(bind, field, field->source, BARE_FIELD_TYPE);
        if (status != BARE_OK || issues != bind->issues) return status;
    }
    return BARE_OK;
}

/* Repeated query or form names append to a scalar array. Counting past the
 * limit only reports once, and rejection clears the record. */
static bare_status bind_repeated(binding *bind, const bare_field *field, bare_str text, char *slot)
{
    if (field->item_type == BARE_FIELD_OBJECT) return rejected(bind, field, field->source, BARE_FIELD_TYPE);
    bare_list_view list;
    memcpy(&list, slot, sizeof(list));
    size_t size = bare_item_size(field);
    bare_status status = BARE_OK;
    if (list.count >= field->max_items) {
        if (list.count == field->max_items) status = rejected(bind, field, field->source, BARE_FIELD_TOO_LONG);
    } else {
        if (!list.items) {
            void *items;
            if (!reserve(bind, field->max_items * size, &items))
                return rejected(bind, field, field->source, BARE_FIELD_TOO_LONG);
            if (!items) return BARE_INTERNAL;
            list.items = items;
        }
        status = bind_scalar(bind, field, field->item_type, text, NULL, (char *)list.items + list.count * size);
    }
    ++list.count;
    memcpy(slot, &list, sizeof(list));
    return status;
}

static bare_status assign(binding *bind, const bare_field *field, bool *seen, size_t index,
                          char *output, bare_str text, yyjson_val *json)
{
    bool repeated = field->type == BARE_FIELD_ARRAY && !json;
    if (seen[index] && !repeated) return rejected(bind, field, field->source, BARE_FIELD_DUPLICATE);
    seen[index] = true;
    char *slot = output + field->offset;
    bare_status status;
    if (json && field->nullable && yyjson_is_null(json)) {
        set_flag(output, field->null_offset);
        status = BARE_OK;
    } else if (field->type == BARE_FIELD_OBJECT) {
        status = json && yyjson_is_obj(json) ? bind_object(bind, field->object, slot, json, NULL, field) :
            rejected(bind, field, field->source, BARE_FIELD_TYPE);
    } else if (field->type == BARE_FIELD_ARRAY) {
        status = json ? bind_array(bind, field, json, slot) : bind_repeated(bind, field, text, slot);
    } else {
        status = bind_scalar(bind, field, field->type, text, json, slot);
    }
    if (status == BARE_OK && field->presence_offset != SIZE_MAX) set_flag(output, field->presence_offset);
    return status;
}

/* Report missing required fields and short arrays after all values arrive. */
static void finish(binding *bind, const bare_contract *contract, const char *output, const bool *seen)
{
    for (size_t i = 0; i < contract->count; ++i) {
        const bare_field *field = &contract->fields[i];
        if (!seen[i]) {
            if (field->presence_offset == SIZE_MAX && !(bind->unreliable_sources & (1U << field->source)))
                rejected(bind, field, field->source, BARE_FIELD_REQUIRED);
        } else if (field->type == BARE_FIELD_ARRAY &&
                   !(field->nullable && bare_model_flag(output, field->null_offset))) {
            bare_list_view list;
            memcpy(&list, output + field->offset, sizeof(list));
            if (list.count < field->min_items) rejected(bind, field, field->source, BARE_FIELD_TOO_SHORT);
        }
    }
}

static bare_status bind_object(binding *bind, const bare_contract *contract, char *output, yyjson_val *object,
                               bool *seen, const bare_field *owner)
{
    bool nested[BARE_CONTRACT_FIELDS] = {0};
    bare_status status = BARE_OK;
    yyjson_obj_iter iter = yyjson_obj_iter_with(object);
    yyjson_val *key;
    while (status == BARE_OK && (key = yyjson_obj_iter_next(&iter))) {
        size_t index = 0;
        bare_str name = {yyjson_get_str(key), yyjson_get_len(key)};
        const bare_field *field = find_field(contract, BARE_BODY_FIELD, name, &index);
        if (field)
            status = assign(bind, field, seen ? seen : nested, index, output, (bare_str){0},
                            yyjson_obj_iter_get_val(key));
        else if (!contract->ignore_unknown)
            status = rejected(bind, owner, BARE_BODY_FIELD, BARE_FIELD_UNKNOWN);
    }
    if (status == BARE_OK && !seen) finish(bind, contract, output, nested);
    return status;
}

static bare_status bind_pairs(binding *bind, bare_field_source source, bare_str input)
{
    if (!input.len) return BARE_OK;
    if (input.len > BARE_FORM_LIMIT) return BARE_TOO_LARGE;
    size_t capacity = input.len;
    char *buffer = bare_request_alloc(bind->request, capacity);
    if (!buffer) return BARE_INTERNAL;
    while (input.len) {
        const char *separator = memchr(input.data, '&', input.len);
        size_t pair = separator ? (size_t)(separator - input.data) : input.len;
        const char *assignment = memchr(input.data, '=', pair);
        if (!assignment || assignment == input.data)
            return rejected(bind, NULL, source, BARE_FIELD_MALFORMED);
        size_t name_len = (size_t)(assignment - input.data);
        size_t decoded;
        if (!bare_form_decode((bare_str){input.data, name_len}, buffer, capacity, &decoded))
            return rejected(bind, NULL, source, BARE_FIELD_MALFORMED);
        size_t index = 0;
        bare_str name = {buffer, decoded};
        const bare_field *field = find_field(bind->contract, source, name, &index);
        bool skip = !field && ((source == BARE_BODY_FIELD && bind->request->csrf_verified && equal(name, "csrf")) ||
                               bind->contract->ignore_unknown);
        if (!bare_form_decode((bare_str){assignment + 1, pair - name_len - 1}, buffer, capacity, &decoded))
            return rejected(bind, field, source, BARE_FIELD_MALFORMED);
        bare_status status = field ? assign(bind, field, bind->seen, index, bind->output,
                                            (bare_str){buffer, decoded}, NULL)
                                   : skip ? BARE_OK : rejected(bind, NULL, source, BARE_FIELD_UNKNOWN);
        if (status != BARE_OK) return status;
        if (!separator) break;
        input.len -= pair + 1;
        input.data = separator + 1;
        if (!input.len) return rejected(bind, NULL, source, BARE_FIELD_MALFORMED);
    }
    return BARE_OK;
}

/* Typed JSON inputs are objects. Bound nesting before constructing a
 * document: a strict contract allows only its declared depth, including in
 * undeclared fields, and one that ignores unknown names allows 16 levels. */
static bool bounded_json(bare_str input, unsigned limit)
{
    bool string = false, escaped = false, root = false;
    unsigned depth = 0;
    for (size_t i = 0; i < input.len; ++i) {
        char c = input.data[i];
        if (string) {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') string = false;
        } else if (c == '"') {
            string = true;
        } else if (c == '{' || c == '[') {
            if ((!depth && (root || c == '[')) || ++depth > limit) return false;
            root = true;
        } else if (c == '}' || c == ']') {
            if (!depth--) return false;
        }
    }
    return root && !string;
}

static bare_status bind_json(binding *bind, bare_str input)
{
    if (input.len > BARE_FORM_LIMIT) return BARE_TOO_LARGE;
    bool ignores = false;
    unsigned depth = bare_contract_depth(bind->contract, &ignores);
    if (!bounded_json(input, ignores ? BARE_JSON_DEPTH : depth))
        return rejected(bind, NULL, BARE_BODY_FIELD, BARE_FIELD_MALFORMED);
    yyjson_doc *doc = yyjson_read(input.data, input.len, 0);
    if (!doc) return rejected(bind, NULL, BARE_BODY_FIELD, BARE_FIELD_MALFORMED);
    yyjson_val *root = yyjson_doc_get_root(doc);
    bare_status status = yyjson_is_obj(root) ?
        bind_object(bind, bind->contract, bind->output, root, bind->seen, NULL) :
        rejected(bind, NULL, BARE_BODY_FIELD, BARE_FIELD_MALFORMED);
    yyjson_doc_free(doc);
    return status;
}

bare_status bare_bind_checked(bare_request *request, const bare_contract *contract, void *output,
                              bare_validation *errors)
{
    if (errors) *errors = (bare_validation){0};
    if (!request || !output || !bare_contract_valid(contract, false)) return BARE_INVALID;
    memset(output, 0, contract->size);
    binding bind = {.request = request, .contract = contract, .output = output, .errors = errors,
                    .array_bytes = BARE_ARRAY_BYTES};
    bare_status status = bind_pairs(&bind, BARE_QUERY_FIELD, bare_request_query(request));
    for (size_t i = 0; status == BARE_OK && i < contract->count; ++i) {
        const bare_field *field = &contract->fields[i];
        if (field->source == BARE_PATH_FIELD) {
            bare_str value = bare_request_param(request, field->name);
            if (value.data) status = assign(&bind, field, bind.seen, i, output, value, NULL);
        }
    }
    bare_str body = bare_request_body(request);
    if (status == BARE_OK && body.len) {
        bare_str type = bare_request_header(request, "Content-Type");
        if (bare_media_type(type, "application/json")) status = bind_json(&bind, body);
        else if ((!request->route || !request->route->api || request->route->machine) &&
                 bare_media_type(type, "application/x-www-form-urlencoded"))
            status = bind_pairs(&bind, BARE_BODY_FIELD, body);
        else status = rejected(&bind, NULL, BARE_BODY_FIELD, BARE_FIELD_MEDIA_TYPE);
    }
    if (status == BARE_OK) finish(&bind, contract, output, bind.seen);
    if (status == BARE_OK && bind.invalid) status = BARE_BAD_INPUT;
    if (status != BARE_OK) memset(output, 0, contract->size);
    return status;
}

bare_status bare_bind(bare_request *request, const bare_contract *contract, void *output)
{
    return bare_bind_checked(request, contract, output, NULL);
}

static bool object_add(yyjson_mut_doc *doc, yyjson_mut_val *object, const char *key,
                       yyjson_mut_val *value)
{
    return yyjson_mut_obj_add_val(doc, object, key, value);
}

static yyjson_mut_val *scalar_json(yyjson_mut_doc *doc, const bare_field *field, bare_field_type type,
                                   const char *slot)
{
    if (type == BARE_FIELD_TEXT) {
        bare_str text;
        memcpy(&text, slot, sizeof(text));
        if (bare_check_text(field, text) != BARE_VALID) return NULL;
        return yyjson_mut_strn(doc, text.data ? text.data : "", text.len);
    }
    if (type == BARE_FIELD_I64) {
        int64_t number;
        memcpy(&number, slot, sizeof(number));
        return bare_check_integer(field, number) == BARE_VALID ? yyjson_mut_sint(doc, number) : NULL;
    }
    bool boolean;
    memcpy(&boolean, slot, sizeof(boolean));
    return yyjson_mut_bool(doc, boolean);
}

static yyjson_mut_val *model_json(yyjson_mut_doc *doc, const bare_contract *contract, const char *model);

static yyjson_mut_val *array_json(yyjson_mut_doc *doc, const bare_field *field, const char *slot)
{
    bare_list_view list;
    memcpy(&list, slot, sizeof(list));
    if (list.count > field->max_items || list.count < field->min_items || (list.count && !list.items))
        return NULL;
    yyjson_mut_val *array = yyjson_mut_arr(doc);
    size_t size = bare_item_size(field);
    for (size_t i = 0; array && i < list.count; ++i) {
        const char *item = (const char *)list.items + i * size;
        yyjson_mut_val *value = field->item_type == BARE_FIELD_OBJECT ? model_json(doc, field->object, item) :
            scalar_json(doc, field, field->item_type, item);
        if (!value || !yyjson_mut_arr_append(array, value)) return NULL;
    }
    return array;
}

static yyjson_mut_val *model_json(yyjson_mut_doc *doc, const bare_contract *contract,
                                 const char *model)
{
    yyjson_mut_val *object = yyjson_mut_obj(doc);
    if (!object) return NULL;
    for (size_t i = 0; i < contract->count; ++i) {
        const bare_field *field = &contract->fields[i];
        if (field->presence_offset != SIZE_MAX && !bare_model_flag(model, field->presence_offset)) continue;
        const char *slot = model + field->offset;
        yyjson_mut_val *value = field->nullable && bare_model_flag(model, field->null_offset) ? yyjson_mut_null(doc) :
            field->type == BARE_FIELD_OBJECT ? model_json(doc, field->object, slot) :
            field->type == BARE_FIELD_ARRAY ? array_json(doc, field, slot) :
            scalar_json(doc, field, field->type, slot);
        if (!value || !object_add(doc, object, field->name, value)) return NULL;
    }
    return object;
}

static char *encode(const bare_contract *contract, const void *models, size_t count,
                    bool many, size_t *length)
{
    if (!bare_contract_valid(contract, true) || count > 1000 || (count && !models) ||
        contract->size > SIZE_MAX / (count ? count : 1)) return NULL;
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) return NULL;
    yyjson_mut_val *root = many ? yyjson_mut_arr(doc) : model_json(doc, contract, models);
    bool ok = root != NULL;
    for (size_t i = 0; ok && many && i < count; ++i) {
        yyjson_mut_val *item = model_json(doc, contract, (const char *)models + i * contract->size);
        ok = item && yyjson_mut_arr_append(root, item);
    }
    yyjson_mut_doc_set_root(doc, root);
    char *json = ok ? yyjson_mut_write(doc, 0, length) : NULL;
    yyjson_mut_doc_free(doc);
    return json;
}

char *bare_json_encode(const bare_contract *contract, const void *model, size_t *length)
{
    return encode(contract, model, 1, false, length);
}

static bare_response *render(bare_request *request, const bare_contract *contract,
                             const void *models, size_t count, bool many)
{
    size_t len = 0;
    char *json = encode(contract, models, count, many, &len);
    bare_response *response = json ? bare_reply(request, 200, "application/json", (bare_str){json, len}) : NULL;
    free(json);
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
    static const char *const names[] = {"", "public", "session", "bearer", "workspace", "optional_session"};
    return names[access];
}

static bool add_type(yyjson_mut_doc *doc, yyjson_mut_val *schema, const char *name, bool nullable)
{
    if (!nullable) return yyjson_mut_obj_add_str(doc, schema, "type", name);
    yyjson_mut_val *types = yyjson_mut_arr(doc);
    return object_add(doc, schema, "type", types) && yyjson_mut_arr_add_str(doc, types, name) &&
        yyjson_mut_arr_add_str(doc, types, "null");
}

static yyjson_mut_val *schema_scalar(yyjson_mut_doc *doc, const bare_field *field, bare_field_type type,
                                     bool nullable)
{
    static const char *const names[] = {"string", "integer", "boolean"};
    yyjson_mut_val *value = yyjson_mut_obj(doc);
    if (!add_type(doc, value, names[type], nullable)) return NULL;
    if (type == BARE_FIELD_TEXT &&
        !yyjson_mut_obj_add_uint(doc, value, "x-max-bytes", field->max_bytes)) return NULL;
    if (type == BARE_FIELD_I64 &&
        !yyjson_mut_obj_add_str(doc, value, "format", "int64")) return NULL;
    const bare_rules *rules = field->rules;
    if (rules && ((rules->min_bytes && !yyjson_mut_obj_add_uint(doc, value, "x-min-bytes", rules->min_bytes)) ||
        (rules->nonblank && !yyjson_mut_obj_add_bool(doc, value, "x-nonblank", true)) ||
        (rules->format == BARE_TEXT_SLUG &&
            !yyjson_mut_obj_add_str(doc, value, "pattern", "^[a-z0-9][a-z0-9-]*$")) ||
        (rules->format == BARE_TEXT_EMAIL && !yyjson_mut_obj_add_str(doc, value, "format", "email")) ||
        (rules->has_minimum && !yyjson_mut_obj_add_sint(doc, value, "minimum", rules->minimum)) ||
        (rules->has_maximum && !yyjson_mut_obj_add_sint(doc, value, "maximum", rules->maximum))))
        return NULL;
    if (rules && rules->choice_count) {
        yyjson_mut_val *choices = yyjson_mut_arr(doc);
        if (!object_add(doc, value, "enum", choices)) return NULL;
        for (size_t i = 0; i < rules->choice_count; ++i)
            if (!yyjson_mut_arr_add_str(doc, choices, rules->choices[i])) return NULL;
        if (nullable && !yyjson_mut_arr_add_null(doc, choices)) return NULL;
    }
    return value;
}

static yyjson_mut_val *schema_object(yyjson_mut_doc *, const bare_contract *, bare_field_source,
                                     const char *title, bool nullable);

static yyjson_mut_val *schema_field(yyjson_mut_doc *doc, const bare_field *field)
{
    if (field->type == BARE_FIELD_OBJECT)
        return schema_object(doc, field->object, field->source, NULL, field->nullable);
    if (field->type != BARE_FIELD_ARRAY) return schema_scalar(doc, field, field->type, field->nullable);
    yyjson_mut_val *array = yyjson_mut_obj(doc);
    yyjson_mut_val *items = field->item_type == BARE_FIELD_OBJECT ?
        schema_object(doc, field->object, field->source, NULL, false) :
        schema_scalar(doc, field, field->item_type, false);
    if (!add_type(doc, array, "array", field->nullable) || !object_add(doc, array, "items", items) ||
        !yyjson_mut_obj_add_uint(doc, array, "maxItems", field->max_items) ||
        (field->min_items && !yyjson_mut_obj_add_uint(doc, array, "minItems", field->min_items))) return NULL;
    return array;
}

static yyjson_mut_val *schema_object(yyjson_mut_doc *doc, const bare_contract *contract,
                                     bare_field_source source, const char *title, bool nullable)
{
    yyjson_mut_val *object = yyjson_mut_obj(doc);
    yyjson_mut_val *fields = yyjson_mut_obj(doc);
    yyjson_mut_val *required = yyjson_mut_arr(doc);
    if (!object_add(doc, object, "properties", fields) || !required ||
        !add_type(doc, object, "object", nullable) ||
        (title && !yyjson_mut_obj_add_str(doc, object, "title", title)) ||
        (!contract->ignore_unknown && !yyjson_mut_obj_add_bool(doc, object, "additionalProperties", false)))
        return NULL;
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

static bool validation_details(yyjson_mut_doc *doc, yyjson_mut_val *error,
                               const bare_validation *report)
{
    yyjson_mut_val *fields = yyjson_mut_arr(doc);
    if (!object_add(doc, error, "fields", fields) ||
        !yyjson_mut_obj_add_bool(doc, error, "truncated",
                                 report->truncated || report->count > BARE_VALIDATION_LIMIT))
        return false;
    for (size_t i = 0; i < report->count && i < BARE_VALIDATION_LIMIT; ++i) {
        const bare_validation_issue *issue = &report->issues[i];
        yyjson_mut_val *field = yyjson_mut_obj(doc);
        if ((issue->field && !yyjson_mut_obj_add_str(doc, field, "field", issue->field)) ||
            !yyjson_mut_obj_add_str(doc, field, "source", bare_field_source_name(issue->source)) ||
            !yyjson_mut_obj_add_str(doc, field, "code", bare_validation_code_name(issue->code)) ||
            !yyjson_mut_arr_append(fields, field)) return false;
    }
    return true;
}

bare_response *bare_validation_error(bare_request *request, const bare_validation *report)
{
    if (!report || !report->count) return bare_error(request, BARE_BAD_INPUT);
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) return bare_error(request, BARE_INTERNAL);
    yyjson_mut_val *root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_val *error = object_child(doc, root, "error");
    bool ok = yyjson_mut_obj_add_uint(doc, error, "status", 422) &&
        validation_details(doc, error, report);
    size_t len;
    char *json = ok ? yyjson_mut_write(doc, 0, &len) : NULL;
    bare_response *response = json ? bare_reply(request, 422, "application/json", (bare_str){json, len}) : NULL;
    free(json);
    yyjson_mut_doc_free(doc);
    return response ? response : bare_error(request, BARE_INTERNAL);
}

static bool binary_content(yyjson_mut_doc *doc, yyjson_mut_val *parent, const char *media)
{
    yyjson_mut_val *content = object_child(doc, parent, "content");
    yyjson_mut_val *binary = object_child(doc, content, media ? media : "application/octet-stream");
    return binary != NULL;
}

static bool binary_responses(yyjson_mut_doc *doc, yyjson_mut_val *responses, yyjson_mut_val *success,
                             const char *media)
{
    yyjson_mut_val *partial = object_child(doc, responses, "206");
    return binary_content(doc, success, media) && binary_content(doc, partial, media) &&
        yyjson_mut_obj_add_str(doc, partial, "description", "Partial content") &&
        yyjson_mut_obj_add_str(doc, object_child(doc, responses, "304"), "description", "Not modified") &&
        yyjson_mut_obj_add_str(doc, object_child(doc, responses, "416"), "description", "Range not satisfiable");
}

static bool json_response(yyjson_mut_doc *doc, yyjson_mut_val *success, const bare_route *route)
{
    yyjson_mut_val *content = object_child(doc, success, "content");
    yyjson_mut_val *json = object_child(doc, content, "application/json");
    yyjson_mut_val *schema = schema_object(doc, route->output, BARE_OUTPUT_FIELD, route->output->name, false);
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
    yyjson_mut_val *properties = object_child(doc, details, "properties");
    yyjson_mut_val *status = object_child(doc, properties, "status");
    yyjson_mut_val *fields = object_child(doc, properties, "fields");
    yyjson_mut_val *truncated = object_child(doc, properties, "truncated");
    yyjson_mut_val *field = object_child(doc, fields, "items");
    yyjson_mut_val *parts = object_child(doc, field, "properties");
    yyjson_mut_val *field_required = yyjson_mut_arr(doc);
    yyjson_mut_val *outer_required = yyjson_mut_arr(doc);
    yyjson_mut_val *inner_required = yyjson_mut_arr(doc);
    return yyjson_mut_obj_add_str(doc, error, "type", "object") &&
        yyjson_mut_arr_add_str(doc, outer_required, "error") && object_add(doc, error, "required", outer_required) &&
        yyjson_mut_obj_add_str(doc, details, "type", "object") &&
        yyjson_mut_arr_add_str(doc, inner_required, "status") && object_add(doc, details, "required", inner_required) &&
        yyjson_mut_obj_add_str(doc, status, "type", "integer") &&
        yyjson_mut_obj_add_str(doc, fields, "type", "array") &&
        yyjson_mut_obj_add_uint(doc, fields, "maxItems", BARE_VALIDATION_LIMIT) &&
        yyjson_mut_obj_add_str(doc, truncated, "type", "boolean") &&
        yyjson_mut_obj_add_str(doc, field, "type", "object") &&
        yyjson_mut_obj_add_str(doc, object_child(doc, parts, "field"), "type", "string") &&
        yyjson_mut_obj_add_str(doc, object_child(doc, parts, "source"), "type", "string") &&
        yyjson_mut_obj_add_str(doc, object_child(doc, parts, "code"), "type", "string") &&
        yyjson_mut_arr_add_str(doc, field_required, "source") &&
        yyjson_mut_arr_add_str(doc, field_required, "code") &&
        object_add(doc, field, "required", field_required);
}

static bool write_header(yyjson_mut_doc *doc, yyjson_mut_val *parameters, const char *name,
                         bool required, const char *description)
{
    yyjson_mut_val *parameter = yyjson_mut_obj(doc);
    return yyjson_mut_obj_add_str(doc, parameter, "name", name) &&
        yyjson_mut_obj_add_str(doc, parameter, "in", "header") &&
        yyjson_mut_obj_add_bool(doc, parameter, "required", required) &&
        yyjson_mut_obj_add_str(doc, parameter, "description", description) &&
        yyjson_mut_obj_add_str(doc, object_child(doc, parameter, "schema"), "type", "string") &&
        yyjson_mut_arr_append(parameters, parameter);
}

static yyjson_mut_val *operation_schema(yyjson_mut_doc *doc, const bare_route *route)
{
    if (!bare_contract_valid(route->input, false) ||
        (!route->binary_output && !bare_contract_valid(route->output, true))) return NULL;
    yyjson_mut_val *op = yyjson_mut_obj(doc);
    yyjson_mut_val *params = yyjson_mut_arr(doc);
    bool body = false, body_required = false, form = route->machine;
    for (size_t i = 0; i < route->input->count; ++i) {
        const bare_field *field = &route->input->fields[i];
        bool required = field->presence_offset == SIZE_MAX || field->source == BARE_PATH_FIELD;
        if (field->source == BARE_BODY_FIELD) {
            body = true;
            body_required = body_required || required;
            form = form && field->type != BARE_FIELD_OBJECT &&
                (field->type != BARE_FIELD_ARRAY || field->item_type != BARE_FIELD_OBJECT);
            continue;
        }
        yyjson_mut_val *param = yyjson_mut_obj(doc);
        if (!yyjson_mut_obj_add_str(doc, param, "name", field->name) ||
            !yyjson_mut_obj_add_str(doc, param, "in", field->source == BARE_PATH_FIELD ? "path" : "query") ||
            !yyjson_mut_obj_add_bool(doc, param, "required", required) ||
            !object_add(doc, param, "schema", schema_field(doc, field)) ||
            !yyjson_mut_arr_append(params, param)) return NULL;
    }
    if (route->conditional_write && !write_header(doc, params, "If-Match", true,
            "Strong ETag observed on the resource")) return NULL;
    if (route->idempotent_write && !write_header(doc, params, "Idempotency-Key", false,
            "Reuse the same key, request body and preconditions when retrying")) return NULL;
    if (yyjson_mut_arr_size(params) && !object_add(doc, op, "parameters", params)) return NULL;
    if (!yyjson_mut_obj_add_str(doc, op, "x-bare-access", access_name(route->access))) return NULL;
    if (route->access != BARE_PUBLIC) {
        yyjson_mut_val *security = yyjson_mut_arr(doc);
        yyjson_mut_val *scheme = yyjson_mut_obj(doc);
        const char *name = route->access == BARE_API_TOKEN ? "bearer" : "session";
        if (!object_add(doc, scheme, name, yyjson_mut_arr(doc)) ||
            !yyjson_mut_arr_append(security, scheme) ||
            (route->access == BARE_OPTIONAL_SESSION && !yyjson_mut_arr_append(security, yyjson_mut_obj(doc))) ||
            !object_add(doc, op, "security", security)) return NULL;
    }
    if (route->machine && !yyjson_mut_obj_add_bool(doc, op, "x-bare-machine", true)) return NULL;
    if (route->spool_body) {
        yyjson_mut_val *request_body = object_child(doc, op, "requestBody");
        if (body || !yyjson_mut_obj_add_bool(doc, request_body, "required", true) ||
            !binary_content(doc, request_body, NULL)) return NULL;
    } else if (body) {
        yyjson_mut_val *request_body = object_child(doc, op, "requestBody");
        yyjson_mut_val *input_content = object_child(doc, request_body, "content");
        yyjson_mut_val *input_json = object_child(doc, input_content, "application/json");
        const char *title = route->input->name;
        if (!yyjson_mut_obj_add_bool(doc, request_body, "required", body_required) ||
            !object_add(doc, input_json, "schema", schema_object(doc, route->input, BARE_BODY_FIELD, title, false)))
            return NULL;
        /* Machine routes also bind URL-encoded forms of scalar and repeated fields. */
        if (form && !object_add(doc, object_child(doc, input_content, "application/x-www-form-urlencoded"),
                                "schema", schema_object(doc, route->input, BARE_BODY_FIELD, title, false)))
            return NULL;
    }
    yyjson_mut_val *responses = object_child(doc, op, "responses");
    yyjson_mut_val *success = object_child(doc, responses, "200");
    yyjson_mut_val *error = object_child(doc, responses, "default");
    if (!yyjson_mut_obj_add_str(doc, success, "description", "Success") ||
        !(route->binary_output ? binary_responses(doc, responses, success, route->binary_media_type) : json_response(doc, success, route)) ||
        !error_response(doc, error)) return NULL;
    if (route->input->count && !error_response(doc, object_child(doc, responses, "422"))) return NULL;
    if (route->conditional_write && (!error_response(doc, object_child(doc, responses, "412")) ||
        !error_response(doc, object_child(doc, responses, "428")))) return NULL;
    if (route->idempotent_write && !error_response(doc, object_child(doc, responses, "409"))) return NULL;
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
        if (ok && route->name) ok = yyjson_mut_obj_add_str(doc, root, "name", route->name);
        if (ok && route->machine) ok = yyjson_mut_obj_add_bool(doc, root, "machine", true);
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
