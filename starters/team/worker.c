#include "app.h"
#include "data_jobs.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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

static bare_status capture(int directory, const bare_job *job)
{
    if (strcmp(job->kind, "issue_changed")) return BARE_INVALID;
    char destination[64], temporary[128], secret[65];
    if (app_secret(secret) != BARE_OK) return BARE_INTERNAL;
    snprintf(destination, sizeof(destination), "job-%lld.eml", (long long)job->id);
    snprintf(temporary, sizeof(temporary), ".%s.tmp", secret);
    int fd = openat(directory, temporary, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return BARE_IO;
    const char *subject = app_translate(job->locale, "issue_changed");
    bool ok = write_all(fd, BARE_STR("Subject: ")) && write_all(fd, app_string(subject)) &&
              write_all(fd, BARE_STR("\nContent-Type: text/plain; charset=UTF-8\n\n")) &&
              write_all(fd, (bare_str){job->payload, job->payload_size}) &&
              write_all(fd, BARE_STR("\n")) && fsync(fd) == 0;
    if (close(fd)) ok = false;
    if (ok && linkat(directory, temporary, directory, destination, 0) && errno != EEXIST) ok = false;
    unlinkat(directory, temporary, 0);
    if (ok && fsync(directory)) ok = false;
    return ok ? BARE_OK : BARE_IO;
}

bare_status app_worker_once(app_state *app, const char *directory, const char *export_directory)
{
    bare_job job;
    bare_status status = bare_job_claim(app->db, app_now(app), 30, &job);
    if (status == BARE_OK) {
        if (!strcmp(job.kind, BARE_WEBHOOK_JOB)) {
            status = bare_webhook_send(&app->webhooks, &job, app->webhook_key, app_now(app));
        } else if (!strcmp(job.kind, APP_EXPORT_JOB) || !strcmp(job.kind, APP_RETENTION_JOB)) {
            status = app_data_job(app, export_directory, &job);
        } else {
            int fd = open(directory, O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
            status = fd < 0 ? BARE_IO : capture(fd, &job);
            if (fd >= 0) close(fd);
        }
        if (status == BARE_OK) status = bare_job_ack(app->db, app_now(app), &job);
        else {
            fprintf(stderr, "job id=%" PRId64 " attempt=%u status=%d\n", job.id, job.attempt, status);
            bare_status failed = bare_job_fail(app->db, app_now(app), &job);
            if (failed == BARE_OK) status = BARE_OK;
        }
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
