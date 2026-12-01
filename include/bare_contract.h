#ifndef BARE_CONTRACT_H
#define BARE_CONTRACT_H

#include "bare.h"

typedef enum { BARE_FIELD_TEXT, BARE_FIELD_I64, BARE_FIELD_BOOL } bare_field_type;
typedef enum { BARE_PATH_FIELD, BARE_QUERY_FIELD, BARE_BODY_FIELD, BARE_OUTPUT_FIELD } bare_field_source;

typedef struct {
    const char *name;
    bare_field_type type;
    bare_field_source source;
    size_t offset;
    size_t presence_offset; /* SIZE_MAX means required. */
    size_t max_bytes;
} bare_field;

struct bare_contract {
    const char *name;
    const char *source;
    size_t size;
    const bare_field *fields;
    size_t count;
};

/* Generated binders zero typed records and fill request-owned views. Strict
 * binding rejects duplicate or undeclared input fields and non-scalar JSON. */
bare_status bare_bind(bare_request *, const bare_contract *, void *output);
/* Render synchronously. The model and its views only need to live for the call. */
bare_response *bare_json(bare_request *, const bare_contract *, const void *model);
bare_response *bare_json_list(bare_request *, const bare_contract *, const void *models, size_t count);
/* These build heap-owned documents. Release with free(). */
char *bare_openapi(const bare_app *, const char *title, size_t *length);
char *bare_explain_route(const bare_app *, bare_method, const char *path, size_t *length);
const char *bare_method_name(bare_method);
const char *bare_json_version(void);
#endif
