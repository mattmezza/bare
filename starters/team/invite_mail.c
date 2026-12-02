#include "invite_mail.h"
#include "mail_templates.h"

#include <openssl/crypto.h>
#include <openssl/hmac.h>
#include <string.h>

bare_status app_invite_mail_token(const app_state *app, bare_str nonce, char token[65])
{
    static const char hex[] = "0123456789abcdef";
    if (!app->invite_key || nonce.len != 64) return BARE_INVALID;
    unsigned char hash[32];
    unsigned length;
    if (!HMAC(EVP_sha256(), app->invite_key, 64, (const unsigned char *)nonce.data, nonce.len, hash, &length) ||
        length != sizeof(hash)) return BARE_INTERNAL;
    for (size_t i = 0; i < sizeof(hash); ++i) {
        token[2 * i] = hex[hash[i] >> 4];
        token[2 * i + 1] = hex[hash[i] & 15];
    }
    token[64] = '\0';
    OPENSSL_cleanse(hash, sizeof(hash));
    return BARE_OK;
}

typedef struct { bare_str digest; int64_t now; char recipient[255], workspace[41]; } invitation_mail;

static bare_status read_invitation(const bare_row *row, void *context)
{
    invitation_mail *invite = context;
    bare_status status = app_copy_column(row, 0, invite->recipient, sizeof(invite->recipient));
    return status == BARE_OK ? app_copy_column(row, 1, invite->workspace, sizeof(invite->workspace)) : status;
}

static bare_status load_invitation(bare_tx *tx, void *context)
{
    invitation_mail *invite = context;
    const bare_value values[] = {bare_text(invite->digest), bare_i64(invite->now)};
    return bare_tx_query(tx, "SELECT email,workspace FROM invitations WHERE digest=?1 AND expires_at>?2",
                         values, 2, read_invitation, invite);
}

static bare_status send_invitation(app_state *app, const char *directory, const bare_job *job,
                                   const invitation_mail *invite, const char *token)
{
    bare_mail_content content;
    bare_status status = app_render_invitation(job->locale, app_string(invite->workspace), app_string(app->origin),
                                              app_string(token), &content);
    if (status != BARE_OK) return status;
    const bare_mail mail = {.from = app_string(app->mail_from), .to = app_string(invite->recipient),
        .subject = content.subject, .body = content.text, .html = content.html};
    status = app->capture_invitations ? app_capture_mail(directory, job->id, &mail)
                                     : bare_mail_send(&app->mail, NULL, &mail);
    bare_mail_content_destroy(&content);
    return status;
}

bare_status app_invite_mail_deliver(app_state *app, const char *directory, const bare_job *job)
{
    if ((!app->capture_invitations && !app->mail.send) || !app->origin || job->payload_size != 129 ||
        job->payload[64] != '.') return BARE_INVALID;
    invitation_mail invite = {.digest = {job->payload + 65, 64}, .now = app_now(app)};
    bare_status status = bare_db_read(app->db, NULL, load_invitation, &invite);
    if (status != BARE_OK || !invite.recipient[0]) return status;
    char token[65], digest[65];
    status = app_invite_mail_token(app, (bare_str){job->payload, 64}, token);
    if (status == BARE_OK && (!app_digest(app_string(token), digest) || CRYPTO_memcmp(invite.digest.data, digest, 64)))
        status = BARE_INVALID;
    if (status == BARE_OK) status = send_invitation(app, directory, job, &invite, token);
    OPENSSL_cleanse(token, sizeof(token));
    return status;
}
