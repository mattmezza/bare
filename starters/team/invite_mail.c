#include "invite_mail.h"
#include "mail_templates.h"

#include <openssl/crypto.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

bare_status app_invite_mail_token(const app_state *app, bare_str version, bare_str nonce, char token[65])
{
    static const char hex[] = "0123456789abcdef";
    if (nonce.len != 64) return BARE_INVALID;
    unsigned char hash[BARE_SECRET_MAC_LENGTH];
    bare_status status = bare_secret_mac(&app->invite_keys, version, nonce, hash);
    if (status != BARE_OK) return status;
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
    if (job->payload_size < 129 || job->payload_size > 130 + BARE_SECRET_VERSION_LIMIT) return BARE_INVALID;
    size_t prefix = job->payload_size - 129;
    bare_str version = prefix ? (bare_str){job->payload, prefix - 1} : BARE_STR("legacy");
    const char *nonce = job->payload + prefix;
    if (!bare_secret_version_valid(version) || (prefix && nonce[-1] != '.') || nonce[64] != '.')
        return BARE_INVALID;
    invitation_mail invite = {.digest = {nonce + 65, 64}, .now = app_now(app)};
    bare_status status = bare_db_read(app->db, NULL, load_invitation, &invite);
    if (status != BARE_OK || !invite.recipient[0]) return status;
    if ((!app->capture_invitations && !app->mail.send) || !app->origin) return BARE_INVALID;
    char token[65], digest[65];
    status = app_invite_mail_token(app, version, (bare_str){nonce, 64}, token);
    if (status == BARE_OK && (!app_digest(app_string(token), digest) || CRYPTO_memcmp(invite.digest.data, digest, 64)))
        status = BARE_INVALID;
    if (status == BARE_OK) status = send_invitation(app, directory, job, &invite, token);
    OPENSSL_cleanse(token, sizeof(token));
    return status;
}


typedef struct { const bare_secret_ring *ring; int64_t now; bool missing; } secret_inventory;

static bare_status version_row(const bare_row *row, void *context)
{
    secret_inventory *inventory = context;
    bare_str version = bare_row_get(row, 0).bytes;
    bool valid = bare_secret_version_valid(version);
    bool available = valid && bare_secret_has(inventory->ring, version);
    inventory->missing |= !available;
    if (!valid) version = BARE_STR("(invalid)");
    return printf("{\"version\":\"%.*s\",\"active\":%s,\"available\":%s,\"jobs\":%" PRId64 "}\n",
        (int)version.len, version.data, available && version.len == inventory->ring->active.version.len &&
        !memcmp(version.data, inventory->ring->active.version.data, version.len) ? "true" : "false",
        available ? "true" : "false", bare_row_get(row, 1).i64) < 0 ? BARE_IO : BARE_OK;
}

static bare_status inventory_tx(bare_tx *tx, void *context)
{
    secret_inventory *inventory = context;
    const bare_value values[] = {bare_i64(inventory->now), bare_text(inventory->ring->active.version),
        bare_text(inventory->ring->previous_count ? inventory->ring->previous[0].version : (bare_str){0})};
    return bare_tx_query(tx,
        "WITH versions(version, jobs) AS ("
        " SELECT CASE WHEN length(j.payload)=129 THEN 'legacy'"
        " ELSE substr(j.payload,1,instr(j.payload,'.')-1) END,count(*)"
        " FROM bare_jobs j JOIN invitations i ON i.digest=substr(j.payload,-64)"
        " WHERE j.kind='send_invitation' AND j.state IN ('pending','running','failed') AND i.expires_at>?1"
        " GROUP BY 1 UNION ALL SELECT ?2,0 WHERE ?2<>'' UNION ALL SELECT ?3,0 WHERE ?3<>'')"
        " SELECT version,sum(jobs) FROM versions GROUP BY version ORDER BY version",
        values, 3, version_row, inventory);
}

bare_status app_secret_status(app_state *app)
{
    secret_inventory inventory = {.ring = &app->invite_keys, .now = app_now(app)};
    bare_status status = bare_db_read(app->db, NULL, inventory_tx, &inventory);
    return status == BARE_OK && inventory.missing ? BARE_CONFLICT : status;
}
