#include "app.h"
#include "attachments.h"
#include "data_jobs.h"
#include "invite_mail.h"
#include "mail_templates.h"
#include "storage_jobs.h"

#include <stdio.h>
#include <string.h>

static bare_status capture_issue_change(const char *directory, const bare_job *job)
{
    bare_mail_content content;
    bare_status status = app_render_issue_changed(job->locale, (bare_str){job->payload, job->payload_size}, &content);
    if (status != BARE_OK) return status;
    const bare_mail mail = {.from = BARE_STR("jobs@example.test"), .to = BARE_STR("capture@example.test"),
        .subject = content.subject, .body = content.text, .html = content.html};
    status = app_capture_mail(directory, job->id, &mail);
    bare_mail_content_destroy(&content);
    return status;
}

bare_status app_worker_once(app_state *app, const char *directory, const char *export_directory)
{
    bare_job job;
    bare_status status = bare_job_claim(app->db, app_now(app), 30, &job);
    if (status == BARE_OK) {
        bare_span span;
        bare_trace_context parent = {0};
        if (app->tracer) bare_job_trace(app->db, &job, &parent);
        bool traced = bare_span_begin(app->tracer, "job.process", BARE_SPAN_CONSUMER, parent, &span);
        const char *kind = job.kind;
        if (!strcmp(job.kind, BARE_WEBHOOK_JOB)) {
            status = bare_webhook_send(&app->webhooks, &job, app->webhook_key, app_now(app));
        } else if (!strcmp(job.kind, APP_EXPORT_JOB) || !strcmp(job.kind, APP_RETENTION_JOB)) {
            status = app_data_job(app, export_directory, &job);
        } else if (!strcmp(job.kind, APP_INVITE_MAIL_JOB)) {
            status = app_invite_mail_deliver(app, directory, &job);
        } else if (!strcmp(job.kind, APP_THUMBNAIL_JOB)) {
            status = app_attachment_thumbnail(app, &job);
        } else if (!strcmp(job.kind, APP_S3_DELETE_JOB)) {
            status = app_storage_cleanup(app, &job);
        } else if (!strcmp(job.kind, "issue_changed")) {
            status = capture_issue_change(directory, &job);
        } else {
            kind = "unknown";
            status = BARE_INVALID;
        }
        bare_status work = status;
        bare_status settled = work == BARE_OK ? bare_job_ack(app->db, app_now(app), &job) :
                                                bare_job_fail(app->db, app_now(app), &job);
        if (app->logger) {
            const bare_log_field fields[] = {bare_log_int("job_id", job.id), bare_log_uint("attempt", job.attempt),
                bare_log_text("kind", app_string(kind)), bare_log_int("work_status", work),
                bare_log_int("settlement_status", settled)};
            bare_log_level level = settled != BARE_OK ? BARE_LOG_ERROR : work != BARE_OK ? BARE_LOG_WARN : BARE_LOG_INFO;
            bare_trace_context log_trace = {0};
            if (traced) log_trace = span.record.context;
            bare_log_write(app->logger, &(bare_log_event){.name = "job.attempt.completed", .level = level,
                .fields = fields, .field_count = sizeof(fields) / sizeof(*fields),
                .trace = log_trace});
        }
        if (traced) bare_span_end(app->tracer, &span, work != BARE_OK || settled != BARE_OK);
        status = work != BARE_OK && settled != BARE_OK ? work : settled;
    }
    return status;
}

static bare_status job_status(const bare_row *row, void *context)
{
    (void)context;
    bare_str state = bare_row_get(row, 1).bytes;
    bare_str kind = bare_row_get(row, 2).bytes;
    printf("%lld\t%.*s\t%.*s\t%lld\n", (long long)bare_row_get(row, 0).i64,
           (int)state.len, state.data, (int)kind.len, kind.data, (long long)bare_row_get(row, 3).i64);
    return BARE_OK;
}

bare_status app_jobs_list(bare_tx *tx, void *context)
{
    return bare_tx_query(tx, "SELECT id,state,kind,attempts FROM bare_jobs ORDER BY id DESC LIMIT 100",
                         NULL, 0, job_status, context);
}
