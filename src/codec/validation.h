#ifndef BARE_INTERNAL_VALIDATION_H
#define BARE_INTERNAL_VALIDATION_H

#include "bare_contract.h"

enum { BARE_CONTRACT_FIELDS = 64 };

bool bare_contract_valid(const bare_contract *, bool output);
bool bare_valid_utf8(bare_str);
bare_validation_code bare_check_text(const bare_field *, bare_str);
bare_validation_code bare_check_integer(const bare_field *, int64_t);
const char *bare_field_source_name(bare_field_source);

#endif
