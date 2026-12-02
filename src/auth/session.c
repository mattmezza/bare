#include "bare_session.h"
#include "internal.h"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <string.h>

static bool hex_token(bare_str value)
{
    if (!value.data || value.len != BARE_SECRET_LENGTH) return false;
    for (size_t i = 0; i < value.len; ++i) {
        char c = value.data[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

static void hex_encode(const unsigned char bytes[32], char out[BARE_SECRET_BUFFER])
{
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < 32; ++i) {
        out[2 * i] = digits[bytes[i] >> 4];
        out[2 * i + 1] = digits[bytes[i] & 15];
    }
    out[BARE_SECRET_LENGTH] = '\0';
}

bare_status bare_secret_generate(char out[BARE_SECRET_BUFFER])
{
    if (!out) return BARE_INVALID;
    unsigned char bytes[32];
    bool ok = RAND_bytes(bytes, sizeof(bytes)) == 1;
    if (ok) hex_encode(bytes, out);
    OPENSSL_cleanse(bytes, sizeof(bytes));
    return ok ? BARE_OK : BARE_INTERNAL;
}

bool bare_secret_digest(bare_str token, char out[BARE_SECRET_BUFFER])
{
    if (!out || !hex_token(token)) return false;
    unsigned char bytes[32];
    size_t length = 0;
    bool ok = EVP_Q_digest(NULL, "SHA256", NULL, token.data, token.len, bytes, &length) == 1 && length == sizeof(bytes);
    if (ok) hex_encode(bytes, out);
    OPENSSL_cleanse(bytes, sizeof(bytes));
    return ok;
}

void bare_session_clear(bare_session_ticket *ticket)
{
    if (ticket) OPENSSL_cleanse(ticket, sizeof(*ticket));
}

bare_status bare_session_prepare(bare_session_ticket *ticket)
{
    if (!ticket) return BARE_INVALID;
    bare_status status = bare_secret_generate(ticket->token);
    if (status == BARE_OK) status = bare_secret_generate(ticket->csrf);
    if (status == BARE_OK && !bare_secret_digest((bare_str){ticket->token, BARE_SECRET_LENGTH}, ticket->digest))
        status = BARE_INTERNAL;
    if (status != BARE_OK) bare_session_clear(ticket);
    return status;
}

bare_status bare_session_create(bare_tx *tx, const bare_session_ticket *ticket, int64_t user, int64_t expires)
{
    if (!tx || !ticket || user <= 0 || expires <= 0) return BARE_INVALID;
    bare_str digest = {ticket->digest, BARE_SECRET_LENGTH};
    bare_str csrf = {ticket->csrf, BARE_SECRET_LENGTH};
    if (!hex_token(digest) || !hex_token(csrf)) return BARE_INVALID;
    const bare_value values[] = {bare_text(digest), bare_i64(user), bare_text(csrf), bare_i64(expires)};
    return bare_tx_exec(tx, "INSERT INTO sessions(digest,user_id,csrf,expires_at) VALUES(?1,?2,?3,?4)",
                        values, 4, NULL);
}

static bare_status read_session(const bare_row *row, void *context)
{
    bare_session_record *record = context;
    bare_str csrf = bare_row_get(row, 1).bytes;
    if (!hex_token(csrf)) return BARE_INTERNAL;
    record->user_id = bare_row_get(row, 0).i64;
    record->expires_at = bare_row_get(row, 2).i64;
    memcpy(record->csrf, csrf.data, csrf.len);
    return BARE_OK;
}

bare_status bare_session_read(bare_tx *tx, bare_str digest, int64_t now, bare_session_record *out)
{
    if (!out) return BARE_INVALID;
    *out = (bare_session_record){0};
    if (!tx || !hex_token(digest) || now < 0) return BARE_INVALID;
    const bare_value values[] = {bare_text(digest), bare_i64(now)};
    bare_status status = bare_tx_query(tx, "SELECT user_id,csrf,expires_at FROM sessions WHERE digest=?1 AND expires_at>?2",
                                      values, 2, read_session, out);
    if (status != BARE_OK) *out = (bare_session_record){0};
    return status == BARE_OK && out->user_id <= 0 ? BARE_UNAUTHENTICATED : status;
}

bare_status bare_session_revoke(bare_tx *tx, bare_str digest, int64_t user, int64_t now, bool *removed)
{
    if (removed) *removed = false;
    if (!tx || !hex_token(digest) || user <= 0 || now < 0) return BARE_INVALID;
    const bare_value values[] = {bare_text(digest), bare_i64(user), bare_i64(now)};
    int64_t count = 0;
    bare_status status = bare_tx_exec(tx,
        "DELETE FROM sessions WHERE digest=?1 AND user_id=?2 AND (?3=0 OR expires_at>?3)", values, 3, &count);
    if (removed && status == BARE_OK) *removed = count == 1;
    return status;
}

bool bare_session_csrf(const char expected[BARE_SECRET_BUFFER], bare_str submitted)
{
    return expected && submitted.data && submitted.len == BARE_SECRET_LENGTH &&
           CRYPTO_memcmp(expected, submitted.data, BARE_SECRET_LENGTH) == 0;
}

bare_status bare_request_set_csrf(bare_request *request, bare_str token)
{
    if (!request || request->csrf_token || !hex_token(token)) return BARE_INVALID;
    request->csrf_token = bare_copy(request, token);
    return request->csrf_token ? BARE_OK : BARE_INTERNAL;
}

bare_str bare_request_csrf(const bare_request *request)
{
    return request && request->csrf_token ?
        (bare_str){request->csrf_token, BARE_SECRET_LENGTH} : (bare_str){0};
}
