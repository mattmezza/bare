#ifndef APP_INVITE_MAIL_H
#define APP_INVITE_MAIL_H
#include "app.h"

#define APP_INVITE_MAIL_JOB "send_invitation"

bare_status app_invite_mail_token(const app_state *, bare_str nonce, char token[65]);
bare_status app_invite_mail_deliver(app_state *, const char *directory, const bare_job *);
/* Publish one private capture per job ID, including across worker retries. */
bare_status app_capture_mail(const char *directory, int64_t id, const bare_mail *);
#endif
