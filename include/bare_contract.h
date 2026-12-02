#ifndef BARE_CONTRACT_H
#define BARE_CONTRACT_H

#include "bare.h"

typedef enum { BARE_FIELD_TEXT, BARE_FIELD_I64, BARE_FIELD_BOOL } bare_field_type;
typedef enum { BARE_PATH_FIELD, BARE_QUERY_FIELD, BARE_BODY_FIELD, BARE_OUTPUT_FIELD } bare_field_source;

typedef enum { BARE_TEXT_PLAIN, BARE_TEXT_SLUG, BARE_TEXT_EMAIL } bare_text_format;

/* Rules and choice strings are borrowed for the lifetime of the contract.
 * Text lengths count UTF-8 bytes. Choices compare exact, case-sensitive bytes. */
typedef struct {
    size_t min_bytes;
    bool nonblank;
    bare_text_format format;
    const char *const *choices;
    size_t choice_count;
    bool has_minimum;
    bool has_maximum;
    int64_t minimum;
    int64_t maximum;
} bare_rules;

typedef struct {
    const char *name;
    bare_field_type type;
    bare_field_source source;
    size_t offset;
    size_t presence_offset; /* SIZE_MAX means required. */
    size_t max_bytes;
    const bare_rules *rules;
} bare_field;

struct bare_contract {
    const char *name;
    const char *source;
    size_t size;
    const bare_field *fields;
    size_t count;
};

typedef enum {
    BARE_VALID = 0, BARE_FIELD_REQUIRED, BARE_FIELD_DUPLICATE, BARE_FIELD_UNKNOWN,
    BARE_FIELD_MALFORMED, BARE_FIELD_MEDIA_TYPE, BARE_FIELD_TYPE, BARE_FIELD_TOO_SHORT,
    BARE_FIELD_TOO_LONG, BARE_FIELD_BLANK, BARE_FIELD_FORMAT, BARE_FIELD_CHOICE,
    BARE_FIELD_TOO_SMALL, BARE_FIELD_TOO_LARGE, BARE_FIELD_INVALID
} bare_validation_code;

typedef struct {
    const char *field; /* Declaration name, or NULL for a source-level issue. */
    bare_field_source source;
    bare_validation_code code;
} bare_validation_issue;

enum { BARE_VALIDATION_LIMIT = 32 };

typedef struct {
    bare_validation_issue issues[BARE_VALIDATION_LIMIT];
    size_t count;
    bool truncated;
} bare_validation;

/* Binders fill request-owned views. On input rejection the typed record is
 * cleared. Strict binding rejects duplicates, unknown fields and nested JSON.
 * The optional caller-owned report is reset. Field names borrow the contract.
 * Call from the handler or another thread owning the request. */
bare_status bare_bind(bare_request *, const bare_contract *, void *output);
bare_status bare_bind_checked(bare_request *, const bare_contract *, void *output, bare_validation *);
/* Check a caller-owned typed input or output. The report is optional and reset.
 * Set optional presence flags and supply non-NULL views for present text. */
bare_status bare_validate(const bare_contract *, const void *model, bare_validation *);
/* Append a semantic error to a zero-initialized or existing report. Use a
 * trusted field name and keep it alive as long as the report is read. */
void bare_validation_add(bare_validation *, const char *field, bare_field_source, bare_validation_code);
const char *bare_validation_code_name(bare_validation_code);
/* Serialize a report as a request-owned 422 JSON response during the call. */
bare_response *bare_validation_error(bare_request *, const bare_validation *);
/* Render synchronously. The model and its views only need to live for the call. */
bare_response *bare_json(bare_request *, const bare_contract *, const void *model);
bare_response *bare_json_list(bare_request *, const bare_contract *, const void *models, size_t count);
/* Serialize one output to heap-owned JSON. Release with free(). */
char *bare_json_encode(const bare_contract *, const void *model, size_t *length);
/* These build heap-owned documents. Release with free(). */
char *bare_openapi(const bare_app *, const char *title, size_t *length);
char *bare_explain_route(const bare_app *, bare_method, const char *path, size_t *length);
const char *bare_method_name(bare_method);
const char *bare_json_version(void);
#endif
