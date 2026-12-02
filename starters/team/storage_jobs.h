#ifndef APP_STORAGE_JOBS_H
#define APP_STORAGE_JOBS_H
#include "app.h"

#define APP_S3_DELETE_JOB "workspace_s3_delete"

bare_status app_storage_open(app_state *, const char *directory, const char *scratch);
void app_storage_close(app_state *);
bare_status app_storage_file(app_state *, const bare_request *, bool remote, bare_str key, size_t bytes, int *fd);
bool app_files_enabled(const app_state *);
bool app_storage_admit(app_state *);
void app_storage_release(app_state *);
bare_status app_storage_download(app_state *, const bare_request *, bare_str key, size_t expected, int *fd);
bare_status app_storage_enqueue_delete(bare_tx *, bare_str key, int64_t due);
bare_status app_storage_cancel_cleanup(bare_tx *, bare_str key);
bare_status app_storage_cleanup(app_state *, const bare_job *);
#endif
