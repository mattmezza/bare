#ifndef BARE_INTERNAL_VALIDATION_H
#define BARE_INTERNAL_VALIDATION_H

#include "bare_contract.h"

#include <string.h>

enum { BARE_CONTRACT_FIELDS = 64, BARE_CONTRACT_DEPTH = 8, BARE_ARRAY_ITEMS = 1000 };

/* Shared layout of bare_text_list, bare_i64_list, bare_bool_list and generated object lists. */
typedef struct { const void *items; size_t count; } bare_list_view;

bool bare_contract_valid(const bare_contract *, bool output);
/* Declared nesting depth, counting the root object and each array. */
unsigned bare_contract_depth(const bare_contract *, bool *ignores_unknown);
size_t bare_item_size(const bare_field *);
bool bare_valid_utf8(bare_str);
bare_validation_code bare_check_text(const bare_field *, bare_str);
bare_validation_code bare_check_integer(const bare_field *, int64_t);
const char *bare_field_source_name(bare_field_source);

static inline const char *bare_field_report_name(const bare_field *field)
{
    return field->path ? field->path : field->name;
}

static inline bool bare_model_flag(const char *model, size_t offset)
{
    bool value;
    memcpy(&value, model + offset, sizeof(value));
    return value;
}

#endif
