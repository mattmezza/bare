#include "validation.h"

#include <string.h>

static size_t scalar_size(bare_field_type type)
{
    switch (type) {
    case BARE_FIELD_TEXT: return sizeof(bare_str);
    case BARE_FIELD_I64: return sizeof(int64_t);
    case BARE_FIELD_BOOL: return sizeof(bool);
    default: return 0;
    }
}

size_t bare_item_size(const bare_field *field)
{
    return field->item_type == BARE_FIELD_OBJECT ? field->object->size : scalar_size(field->item_type);
}

static size_t field_size(const bare_field *field)
{
    if (field->type == BARE_FIELD_OBJECT) return field->object ? field->object->size : 0;
    return field->type == BARE_FIELD_ARRAY ? sizeof(bare_list_view) : scalar_size(field->type);
}

static bool rules_valid(bare_field_type type, size_t max_bytes, const bare_rules *rules)
{
    if (!rules) return true;
    if (type != BARE_FIELD_TEXT && type != BARE_FIELD_I64) return false;
    if (type == BARE_FIELD_I64) {
        return !rules->min_bytes && !rules->nonblank && rules->format == BARE_TEXT_PLAIN &&
            !rules->choice_count && !rules->text_check &&
            (!rules->has_minimum || !rules->has_maximum || rules->minimum <= rules->maximum);
    }
    if (rules->min_bytes > max_bytes || (unsigned)rules->format > BARE_TEXT_EMAIL ||
        rules->has_minimum || rules->has_maximum || rules->choice_count > 32 || rules->i64_check ||
        (rules->choice_count && !rules->choices)) return false;
    for (size_t i = 0; i < rules->choice_count; ++i)
        if (!rules->choices[i]) return false;
    return true;
}

/* Depth counts the root object as 1, each array and each nested object as one more. */
static bool contract_valid(const bare_contract *contract, bool output, unsigned depth)
{
    if (!contract || !contract->name || !contract->source || !contract->size || depth > BARE_CONTRACT_DEPTH ||
        contract->count > BARE_CONTRACT_FIELDS || (contract->count && !contract->fields)) return false;
    for (size_t i = 0; i < contract->count; ++i) {
        const bare_field *field = &contract->fields[i];
        bare_field_source source = field->source;
        bool array = field->type == BARE_FIELD_ARRAY;
        bare_field_type item = array ? field->item_type : field->type;
        size_t size = field_size(field);
        if (!field->name || !*field->name || (unsigned)field->type > BARE_FIELD_ARRAY || !size ||
            size > contract->size || field->offset > contract->size - size ||
            (field->presence_offset != SIZE_MAX && field->presence_offset > contract->size - sizeof(bool)) ||
            (output ? source != BARE_OUTPUT_FIELD :
             depth > 1 ? source != BARE_BODY_FIELD : (unsigned)source > BARE_BODY_FIELD) ||
            (field->nullable && (source == BARE_PATH_FIELD || source == BARE_QUERY_FIELD ||
                                 field->null_offset > contract->size - sizeof(bool))) ||
            (field->type == BARE_FIELD_OBJECT && source != BARE_BODY_FIELD && source != BARE_OUTPUT_FIELD) ||
            (array && ((unsigned)item > BARE_FIELD_OBJECT || !field->max_items ||
                       field->max_items > BARE_ARRAY_ITEMS || field->min_items > field->max_items ||
                       source == BARE_PATH_FIELD || (source == BARE_QUERY_FIELD && item == BARE_FIELD_OBJECT) ||
                       depth + 1 > BARE_CONTRACT_DEPTH))) return false;
        if (item == BARE_FIELD_OBJECT ? field->rules || !contract_valid(field->object, output, depth + 1 + array)
                                      : field->object || !rules_valid(item, field->max_bytes, field->rules))
            return false;
    }
    return true;
}

bool bare_contract_valid(const bare_contract *contract, bool output)
{
    return contract_valid(contract, output, 1);
}

unsigned bare_contract_depth(const bare_contract *contract, bool *ignores_unknown)
{
    unsigned deepest = 1;
    if (contract->ignore_unknown) *ignores_unknown = true;
    for (size_t i = 0; i < contract->count; ++i) {
        const bare_field *field = &contract->fields[i];
        bool array = field->type == BARE_FIELD_ARRAY;
        unsigned depth = array ? 2 : 1;
        if (field->type == BARE_FIELD_OBJECT || (array && field->item_type == BARE_FIELD_OBJECT))
            depth += bare_contract_depth(field->object, ignores_unknown);
        if (depth > deepest) deepest = depth;
    }
    return deepest;
}

bool bare_valid_utf8(bare_str text)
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

static bool digit(unsigned char c)
{
    return c >= '0' && c <= '9';
}

static bool slug(bare_str text)
{
    if (!text.len) return false;
    for (size_t i = 0; i < text.len; ++i) {
        unsigned char c = (unsigned char)text.data[i];
        if (!digit(c) && !(c >= 'a' && c <= 'z') && !(i && c == '-')) return false;
    }
    return true;
}

static bool email(bare_str text)
{
    size_t at = 0;
    for (size_t i = 0; i < text.len; ++i) {
        unsigned char c = (unsigned char)text.data[i];
        if (c <= ' ' || c >= 127) return false;
        if (c != '@') continue;
        if (!i || at || i + 1 == text.len) return false;
        at = i;
    }
    return at != 0;
}

static bool blank(bare_str text)
{
    for (size_t i = 0; i < text.len; ++i) {
        unsigned char c = (unsigned char)text.data[i];
        if (c != ' ' && !(c >= '\t' && c <= '\r')) return false;
    }
    return true;
}

bare_validation_code bare_check_text(const bare_field *field, bare_str text)
{
    if (text.len > field->max_bytes) return BARE_FIELD_TOO_LONG;
    if (!bare_valid_utf8(text)) return BARE_FIELD_FORMAT;
    const bare_rules *rules = field->rules;
    if (!rules) return BARE_VALID;
    if (text.len < rules->min_bytes) return BARE_FIELD_TOO_SHORT;
    if (rules->nonblank && blank(text)) return BARE_FIELD_BLANK;
    if ((rules->format == BARE_TEXT_SLUG && !slug(text)) ||
        (rules->format == BARE_TEXT_EMAIL && !email(text))) return BARE_FIELD_FORMAT;
    bool chosen = !rules->choice_count;
    for (size_t i = 0; !chosen && i < rules->choice_count; ++i) {
        const char *choice = rules->choices[i];
        chosen = strlen(choice) == text.len && (!text.len || !memcmp(choice, text.data, text.len));
    }
    if (!chosen) return BARE_FIELD_CHOICE;
    return rules->text_check && !rules->text_check(text) ? BARE_FIELD_INVALID : BARE_VALID;
}

bare_validation_code bare_check_integer(const bare_field *field, int64_t value)
{
    const bare_rules *rules = field->rules;
    if (!rules) return BARE_VALID;
    if (rules->has_minimum && value < rules->minimum) return BARE_FIELD_TOO_SMALL;
    if (rules->has_maximum && value > rules->maximum) return BARE_FIELD_TOO_LARGE;
    return rules->i64_check && !rules->i64_check(value) ? BARE_FIELD_INVALID : BARE_VALID;
}

const char *bare_validation_code_name(bare_validation_code code)
{
    static const char *const names[] = {
        "valid", "required", "duplicate", "unknown", "malformed", "media_type",
        "type", "too_short", "too_long", "blank", "format", "choice",
        "too_small", "too_large", "invalid"
    };
    return (unsigned)code <= BARE_FIELD_INVALID ? names[code] : "invalid";
}

const char *bare_field_source_name(bare_field_source source)
{
    static const char *const names[] = {"path", "query", "body", "output"};
    return (unsigned)source <= BARE_OUTPUT_FIELD ? names[source] : "input";
}

void bare_validation_add(bare_validation *errors, const char *field, bare_field_source source,
                         bare_validation_code code)
{
    if (!errors || code == BARE_VALID) return;
    if (errors->count >= BARE_VALIDATION_LIMIT) {
        errors->truncated = true;
        return;
    }
    errors->issues[errors->count++] = (bare_validation_issue){field, source, code};
}

static bare_validation_code validate_scalar(const bare_field *field, bare_field_type type, const char *slot)
{
    if (type == BARE_FIELD_TEXT) {
        bare_str value;
        memcpy(&value, slot, sizeof(value));
        return value.data ? bare_check_text(field, value) : BARE_FIELD_REQUIRED;
    }
    if (type == BARE_FIELD_I64) {
        int64_t value;
        memcpy(&value, slot, sizeof(value));
        return bare_check_integer(field, value);
    }
    return BARE_VALID;
}

static bool validate_object(const bare_contract *, const char *model, bare_validation *);

/* Report one issue per field; an array stops at its first invalid item. */
static bool validate_field(const bare_field *field, const char *model, bare_validation *errors)
{
    if ((field->presence_offset != SIZE_MAX && !bare_model_flag(model, field->presence_offset)) ||
        (field->nullable && bare_model_flag(model, field->null_offset))) return true;
    const char *slot = model + field->offset;
    if (field->type == BARE_FIELD_OBJECT) return validate_object(field->object, slot, errors);
    bare_validation_code code = BARE_VALID;
    if (field->type == BARE_FIELD_ARRAY) {
        bare_list_view list;
        memcpy(&list, slot, sizeof(list));
        size_t size = bare_item_size(field);
        code = list.count > field->max_items ? BARE_FIELD_TOO_LONG :
            list.count < field->min_items ? BARE_FIELD_TOO_SHORT :
            list.count && !list.items ? BARE_FIELD_REQUIRED : BARE_VALID;
        for (size_t i = 0; code == BARE_VALID && i < list.count; ++i) {
            const char *item = (const char *)list.items + i * size;
            if (field->item_type != BARE_FIELD_OBJECT) code = validate_scalar(field, field->item_type, item);
            else if (!validate_object(field->object, item, errors)) return false;
        }
    } else {
        code = validate_scalar(field, field->type, slot);
    }
    if (code == BARE_VALID) return true;
    bare_validation_add(errors, bare_field_report_name(field), field->source, code);
    return false;
}

static bool validate_object(const bare_contract *contract, const char *model, bare_validation *errors)
{
    bool valid = true;
    for (size_t i = 0; i < contract->count; ++i)
        valid = validate_field(&contract->fields[i], model, errors) && valid;
    return valid;
}

bare_status bare_validate(const bare_contract *contract, const void *model, bare_validation *errors)
{
    if (errors) *errors = (bare_validation){0};
    if (!model || (!bare_contract_valid(contract, false) && !bare_contract_valid(contract, true)))
        return BARE_INVALID;
    return validate_object(contract, model, errors) ? BARE_OK : BARE_BAD_INPUT;
}
