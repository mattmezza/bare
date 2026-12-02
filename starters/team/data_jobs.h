#ifndef APP_DATA_JOBS_H
#define APP_DATA_JOBS_H

#include "app.h"

#define APP_EXPORT_JOB "workspace_export"
#define APP_RETENTION_JOB "data_retention"

bare_status app_data_command(app_state *, const char *directory, int argc, char **argv);
bare_status app_data_job(app_state *, const char *directory, const bare_job *);

#endif
