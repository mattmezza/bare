#include "invite_mail.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <openssl/crypto.h>
#include <openssl/hmac.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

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

static bool write_all(int fd, bare_str bytes)
{
    while (bytes.len) {
        ssize_t result = write(fd, bytes.data, bytes.len);
        if (result < 0 && errno == EINTR) continue;
        if (result <= 0) return false;
        bytes.data += result;
        bytes.len -= (size_t)result;
    }
    return true;
}

static bool mail_header(int fd, bare_str name, bare_str value)
{
    return !value.len || (write_all(fd, name) && write_all(fd, value) && write_all(fd, BARE_STR("\n")));
}

bare_status app_capture_mail(const char *path, int64_t id, const bare_mail *mail)
{
    char destination[64], temporary[80], secret[65];
    if (app_secret(secret) != BARE_OK) return BARE_INTERNAL;
    snprintf(destination, sizeof(destination), "job-%" PRId64 ".eml", id);
    snprintf(temporary, sizeof(temporary), ".%s.tmp", secret);
    int directory = open(path, O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (directory < 0) return BARE_IO;
    int fd = openat(directory, temporary, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) {
        close(directory);
        return BARE_IO;
    }
    bool ok = mail_header(fd, BARE_STR("From: "), mail->from) && mail_header(fd, BARE_STR("To: "), mail->to) &&
              mail_header(fd, BARE_STR("Subject: "), mail->subject) &&
              write_all(fd, BARE_STR("Content-Type: text/plain; charset=UTF-8\n\n")) &&
              write_all(fd, mail->body) && write_all(fd, BARE_STR("\n")) && fsync(fd) == 0;
    if (close(fd)) ok = false;
    if (ok && linkat(directory, temporary, directory, destination, 0) && errno != EEXIST) ok = false;
    unlinkat(directory, temporary, 0);
    if (ok && fsync(directory)) ok = false;
    close(directory);
    return ok ? BARE_OK : BARE_IO;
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
    bool german = !strcmp(job->locale, "de");
    const char *format = german ? "Einladung zum Arbeitsbereich %s.\n\nAnmelden: %s/sign-in\nCode: %s\n\nDer Code ist 24 Stunden ab Erstellung gültig."
                                : "You have been invited to the %s workspace.\n\nSign in: %s/sign-in\nInvitation code: %s\n\nThe code expires 24 hours after it was created.";
    char body[640];
    int length = snprintf(body, sizeof(body), format, invite->workspace, app->origin, token);
    if (length < 0 || (size_t)length >= sizeof(body)) return BARE_INTERNAL;
    bare_mail mail = {.from = app_string(app->mail_from), .to = app_string(invite->recipient),
        .subject = app_string(german ? "Einladung zu bare" : "Your bare workspace invitation"),
        .body = {body, (size_t)length}};
    bare_status status = app->capture_invitations ? app_capture_mail(directory, job->id, &mail)
                                                : bare_mail_send(&app->mail, NULL, &mail);
    OPENSSL_cleanse(body, sizeof(body));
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
