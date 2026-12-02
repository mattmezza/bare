#ifndef APP_ATTACHMENTS_H
#define APP_ATTACHMENTS_H
#include "app.h"

#define APP_THUMBNAIL_JOB "attachment_thumbnail"
enum { APP_THUMBNAIL_LIMIT = 192 * 1024 };

bare_status app_attachments_command(app_state *, int argc, char **argv);
bare_status app_attachment_thumbnail(app_state *, const bare_job *);
bare_response *files_preview(bare_request *);

#endif
