#include "bare_write.h"
#include "internal.h"

#include <openssl/evp.h>
#include <string.h>

bool bare_revision_valid(bare_str revision)
{
    if (!revision.data || revision.len != 32) return false;
    for (size_t i = 0; i < revision.len; ++i)
        if (!strchr("0123456789abcdef", revision.data[i]) || !revision.data[i]) return false;
    return true;
}

bare_status bare_revision_match(bare_str submitted, bare_str current)
{
    if (!bare_revision_valid(current)) return BARE_INTERNAL;
    if (!submitted.data) return BARE_PRECONDITION_REQUIRED;
    return bare_revision_valid(submitted) && !memcmp(submitted.data, current.data, 32)
        ? BARE_OK : BARE_PRECONDITION_FAILED;
}

bare_status bare_if_match(const bare_request *request, bare_str current)
{
    if (!request || !bare_revision_valid(current)) return BARE_INVALID;
    bare_str value = bare_request_header(request, "If-Match");
    if (!value.data) return BARE_PRECONDITION_REQUIRED;
    if (value.len > 1024) return BARE_BAD_INPUT;
    /* Require a version observed by the caller for lost-update protection. */
    size_t pos = 0;
    bool match = false;
    while (pos < value.len) {
        while (pos < value.len && (value.data[pos] == ' ' || value.data[pos] == '\t')) ++pos;
        bool weak = value.len - pos >= 2 && !memcmp(value.data + pos, "W/", 2);
        if (weak) pos += 2;
        if (pos == value.len || value.data[pos++] != '"') return BARE_BAD_INPUT;
        size_t start = pos;
        while (pos < value.len && value.data[pos] != '"') {
            unsigned char byte = (unsigned char)value.data[pos++];
            if (byte < 0x21 || byte == 0x7f) return BARE_BAD_INPUT;
        }
        if (pos == value.len) return BARE_BAD_INPUT;
        if (!weak && pos - start == current.len && !memcmp(value.data + start, current.data, current.len))
            match = true;
        ++pos;
        while (pos < value.len && (value.data[pos] == ' ' || value.data[pos] == '\t')) ++pos;
        if (pos == value.len) return match ? BARE_OK : BARE_PRECONDITION_FAILED;
        if (value.data[pos++] != ',') return BARE_BAD_INPUT;
    }
    return BARE_BAD_INPUT;
}

bare_status bare_response_revision(bare_response *response, bare_str revision)
{
    if (!bare_revision_valid(revision)) return BARE_INVALID;
    char tag[35] = {0};
    tag[0] = tag[33] = '"';
    memcpy(tag + 1, revision.data, 32);
    return bare_response_header(response, "ETag", tag);
}

bare_status bare_write_fingerprint(const bare_request *request, unsigned char out[BARE_FINGERPRINT_BYTES])
{
    if (!request || !out || request->spool) return BARE_INVALID;
    const char *method = bare_method_name(bare_request_method(request));
    const bare_str fields[] = {{method, strlen(method)}, bare_request_path(request),
        bare_request_query(request), bare_request_header(request, "If-Match"),
        bare_request_header(request, "Content-Type"), bare_request_body(request)};
    EVP_MD_CTX *hash = EVP_MD_CTX_new();
    bool ok = hash && EVP_DigestInit_ex(hash, EVP_sha256(), NULL) == 1;
    for (size_t i = 0; ok && i < sizeof(fields) / sizeof(*fields); ++i) {
        uint64_t size = fields[i].len;
        unsigned char frame[9] = {fields[i].data != NULL};
        for (unsigned j = 0; j < 8; ++j) frame[8 - j] = (unsigned char)(size >> (8 * j));
        ok = EVP_DigestUpdate(hash, frame, sizeof(frame)) == 1 &&
            (!size || EVP_DigestUpdate(hash, fields[i].data, fields[i].len) == 1);
    }
    unsigned size = 0;
    ok = ok && EVP_DigestFinal_ex(hash, out, &size) == 1 && size == BARE_FINGERPRINT_BYTES;
    EVP_MD_CTX_free(hash);
    return ok ? BARE_OK : BARE_INTERNAL;
}

typedef struct {
    const unsigned char *fingerprint;
    bare_write_result *result;
} lookup;

static bare_status saved_result(const bare_row *row, void *context)
{
    lookup *found = context;
    bare_str fingerprint = bare_row_get(row, 0).bytes;
    bare_str bytes = bare_row_get(row, 1).bytes;
    if (fingerprint.len != BARE_FINGERPRINT_BYTES || bytes.len > BARE_WRITE_RESULT_LIMIT)
        return BARE_INTERNAL;
    if (memcmp(fingerprint.data, found->fingerprint, fingerprint.len)) return BARE_CONFLICT;
    if (bytes.len) memcpy(found->result->bytes, bytes.data, bytes.len);
    found->result->length = bytes.len;
    found->result->replayed = true;
    return BARE_OK;
}

static bool visible_ascii(bare_str value)
{
    if (!value.data || !value.len || value.len > 128) return false;
    for (size_t i = 0; i < value.len; ++i)
        if ((unsigned char)value.data[i] < 0x21 || (unsigned char)value.data[i] > 0x7e)
            return false;
    return true;
}

static bare_value blob(const void *data, size_t length)
{
    return (bare_value){.type = BARE_BLOB, .bytes = {data, length}};
}

bare_status bare_idempotent_write(bare_tx *tx, const bare_idempotency *options,
                                  bare_write_once execute, void *context, bare_write_result *out)
{
    if (!out) return BARE_INVALID;
    *out = (bare_write_result){0};
    if (!tx || !options || !execute || !options->fingerprint || !visible_ascii(options->scope) ||
        !options->ttl_seconds || options->ttl_seconds > 604800 || options->now < 0 ||
        options->now > INT64_MAX - options->ttl_seconds) return BARE_INVALID;
    if (!visible_ascii(options->key)) return BARE_BAD_INPUT;
    const bare_value values[] = {bare_text(options->scope), bare_text(options->key), bare_i64(options->now)};
    lookup found = {options->fingerprint, out};
    bare_status status = bare_tx_query(tx,
        "SELECT fingerprint,result FROM bare_idempotency WHERE scope=?1 AND key=?2 AND expires_at>?3",
        values, 3, saved_result, &found);
    if (status != BARE_OK || out->replayed) return status;
    status = bare_tx_exec(tx, "DELETE FROM bare_idempotency WHERE expires_at<=?1", values + 2, 1, NULL);
    if (status != BARE_OK) return status;
    status = execute(tx, context, out);
    if (status != BARE_OK) return status;
    if (out->length > sizeof(out->bytes) || out->replayed) return BARE_INTERNAL;
    const bare_value stored[] = {values[0], values[1], blob(options->fingerprint, BARE_FINGERPRINT_BYTES),
        blob(out->bytes, out->length), bare_i64(options->now + options->ttl_seconds)};
    int64_t changed = 0;
    status = bare_tx_exec(tx,
        "INSERT INTO bare_idempotency(scope,key,fingerprint,result,expires_at)"
        " SELECT ?1,?2,?3,?4,?5 WHERE (SELECT count(*) FROM bare_idempotency)<4096",
        stored, 5, &changed);
    return status == BARE_OK && !changed ? BARE_BUSY : status;
}
