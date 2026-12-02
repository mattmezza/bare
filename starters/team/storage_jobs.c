#include "storage_jobs.h"

#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <unistd.h>

bare_status app_storage_open(app_state *app, const char *directory, const char *scratch)
{
    app->download_directory = -1;
    if (directory) {
        bare_status status = bare_local_blobs_open(directory, APP_UPLOAD_LIMIT, &app->files);
        if (status != BARE_OK) return status;
    }
    if (app->s3.get) {
        app->download_directory = scratch ? open(scratch, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW) : -1;
        if (app->download_directory < 0) {
            app_storage_close(app);
            return BARE_IO;
        }
    }
    return BARE_OK;
}

void app_storage_close(app_state *app)
{
    if (app->download_directory >= 0) close(app->download_directory);
    app->download_directory = -1;
    bare_local_blobs_close(app->files);
    app->files = NULL;
}

bare_status app_storage_file(app_state *app, const bare_request *request, bool remote, bare_str key,
                             size_t bytes, int *fd)
{
    if (remote) return app_storage_download(app, request, key, bytes, fd);
    return app->files ? bare_local_blob_open(app->files, key, fd) : BARE_IO;
}

bool app_files_enabled(const app_state *app)
{
    return app->files || app->s3.put;
}

bool app_storage_admit(app_state *app)
{
    if (atomic_fetch_add_explicit(&app->remote_files_active, 1, memory_order_relaxed) < 2) return true;
    app_storage_release(app);
    return false;
}

void app_storage_release(app_state *app)
{
    atomic_fetch_sub_explicit(&app->remote_files_active, 1, memory_order_relaxed);
}

typedef struct { int fd; size_t remaining; } destination;

static bare_status download_bytes(void *context, bare_str bytes)
{
    destination *file = context;
    if (bytes.len > file->remaining) return BARE_IO;
    file->remaining -= bytes.len;
    while (bytes.len) {
        ssize_t written = write(file->fd, bytes.data, bytes.len);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) return BARE_IO;
        bytes.data += written;
        bytes.len -= (size_t)written;
    }
    return BARE_OK;
}

static int download_file(int directory)
{
    int fd = openat(directory, ".", O_TMPFILE | O_RDWR | O_CLOEXEC, 0600);
    if (fd >= 0) return fd;
    char secret[65], name[80];
    if (app_secret(secret) != BARE_OK) return -1;
    snprintf(name, sizeof(name), ".download-%s", secret);
    fd = openat(directory, name, O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, 0600);
    if (fd >= 0 && unlinkat(directory, name, 0) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

bare_status app_storage_download(app_state *app, const bare_request *request, bare_str key,
                                 size_t expected, int *out)
{
    if (!app->s3.get || expected > app->s3.max_bytes) return BARE_IO;
    if (!app_storage_admit(app)) return BARE_BUSY;
    int fd = download_file(app->download_directory);
    destination file = {.fd = fd, .remaining = expected};
    bare_status status = fd < 0 ? BARE_IO : bare_blob_get(&app->s3, request, key, download_bytes, &file);
    app_storage_release(app);
    if (status == BARE_OK && (file.remaining || lseek(fd, 0, SEEK_SET) < 0)) status = BARE_IO;
    if (status != BARE_OK && fd >= 0) close(fd);
    if (status == BARE_OK) *out = fd;
    return status;
}

bare_status app_storage_enqueue_delete(bare_tx *tx, bare_str key, int64_t due)
{
    return bare_job_enqueue(tx, &(bare_job_input){.kind = BARE_STR(APP_S3_DELETE_JOB), .payload = key,
        .locale = BARE_STR("en"), .available_at = due, .max_attempts = 12});
}

bare_status app_storage_cancel_cleanup(bare_tx *tx, bare_str key)
{
    int64_t changed;
    const bare_value values[] = {bare_text(key)};
    bare_status status = bare_tx_exec(tx, "DELETE FROM bare_jobs WHERE kind='" APP_S3_DELETE_JOB "'"
                                         " AND payload=?1 AND state='pending'", values, 1, &changed);
    return status == BARE_OK && changed != 1 ? BARE_CONFLICT : status;
}

bare_status app_storage_cleanup(app_state *app, const bare_job *job)
{
    bare_status status = bare_blob_remove(&app->s3, NULL, (bare_str){job->payload, job->payload_size});
    return status == BARE_NOT_FOUND ? BARE_OK : status;
}
