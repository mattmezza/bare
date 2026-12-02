#include "validation.h"

#include <string.h>

static size_t field_size(bare_field_type type)
{
    switch (type) {
    case BARE_FIELD_TEXT: return sizeof(bare_str);
    case BARE_FIELD_I64: return sizeof(int64_t);
    case BARE_FIELD_BOOL: return sizeof(bool);
    }
    return 0;
}

static bool rules_valid(const bare_field *field)
{
    const bare_rules *rules = field->rules;
    if (!rules) return true;
    if (field->type == BARE_FIELD_BOOL) return false;
    if (field->type == BARE_FIELD_I64) {
        return !rules->min_bytes && !rules->nonblank && rules->format == BARE_TEXT_PLAIN &&
            !rules->choice_count && (!rules->has_minimum || !rules->has_maximum ||
                                     rules->minimum <= rules->maximum);
    }
    if (rules->min_bytes > field->max_bytes || (unsigned)rules->format > BARE_TEXT_EMAIL ||
        rules->has_minimum || rules->has_maximum || rules->choice_count > 32 ||
        (rules->choice_count && !rules->choices)) return false;
    for (size_t i = 0; i < rules->choice_count; ++i)
        if (!rules->choices[i]) return false;
    return true;
}

bool bare_contract_valid(const bare_contract *contract, bool output)
{
    if (!contract || !contract->name || !contract->source || !contract->size ||
        contract->count > BARE_CONTRACT_FIELDS || (contract->count && !contract->fields)) return false;
    for (size_t i = 0; i < contract->count; ++i) {
        const bare_field *field = &contract->fields[i];
        size_t size = field_size(field->type);
        if (!field->name || !*field->name || !size || size > contract->size ||
            field->offset > contract->size - size ||
            (field->presence_offset != SIZE_MAX && field->presence_offset > contract->size - sizeof(bool)) ||
            !rules_valid(field) ||
            (output ? field->source != BARE_OUTPUT_FIELD :
             (unsigned)field->source > BARE_BODY_FIELD)) return false;
    }
    return true;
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
    for (size_t i = 0; i < rules->choice_count; ++i) {
        const char *choice = rules->choices[i];
        if (strlen(choice) == text.len && (!text.len || !memcmp(choice, text.data, text.len)))
            return BARE_VALID;
    }
    return rules->choice_count ? BARE_FIELD_CHOICE : BARE_VALID;
}

bare_validation_code bare_check_integer(const bare_field *field, int64_t value)
{
    const bare_rules *rules = field->rules;
    if (!rules) return BARE_VALID;
    if (rules->has_minimum && value < rules->minimum) return BARE_FIELD_TOO_SMALL;
    if (rules->has_maximum && value > rules->maximum) return BARE_FIELD_TOO_LARGE;
    return BARE_VALID;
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

static bare_validation_code validate_field(const bare_field *field, const char *model)
{
    if (field->presence_offset != SIZE_MAX) {
        bool present;
        memcpy(&present, model + field->presence_offset, sizeof(present));
        if (!present) return BARE_VALID;
    }
    const char *slot = model + field->offset;
    if (field->type == BARE_FIELD_TEXT) {
        bare_str value;
        memcpy(&value, slot, sizeof(value));
        return value.data ? bare_check_text(field, value) : BARE_FIELD_REQUIRED;
    }
    if (field->type == BARE_FIELD_I64) {
        int64_t value;
        memcpy(&value, slot, sizeof(value));
        return bare_check_integer(field, value);
    }
    return BARE_VALID;
}

bare_status bare_validate(const bare_contract *contract, const void *model, bare_validation *errors)
{
    if (errors) *errors = (bare_validation){0};
    if (!model || (!bare_contract_valid(contract, false) && !bare_contract_valid(contract, true)))
        return BARE_INVALID;
    bare_status status = BARE_OK;
    for (size_t i = 0; i < contract->count; ++i) {
        const bare_field *field = &contract->fields[i];
        bare_validation_code code = validate_field(field, model);
        if (code == BARE_VALID) continue;
        bare_validation_add(errors, field->name, field->source, code);
        status = BARE_BAD_INPUT;
    }
    return status;
}
