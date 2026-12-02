#ifndef APP_SCHEDULES_H
#define APP_SCHEDULES_H
#include "app.h"

bare_status app_schedule_poll(app_state *, size_t *enqueued);
bare_status app_schedule_status(bare_tx *, void *);
bare_status app_schedule_rows(bare_tx *, bare_row_callback, void *);
#endif
