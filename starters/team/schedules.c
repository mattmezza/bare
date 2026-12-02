#include "schedules.h"
#include "data_jobs.h"

#include <inttypes.h>
#include <stdio.h>

#define LITERAL(text) {(text), sizeof(text) - 1}

static const bare_schedule_spec retention = {
    .name = LITERAL("nightly-retention"), .every_seconds = 24 * 60 * 60, .offset_seconds = 3 * 60 * 60,
    .job = {.kind = LITERAL(APP_RETENTION_JOB), .locale = LITERAL("en"), .max_attempts = 8},
    .overlap = BARE_SCHEDULE_COALESCE,
};

bare_status app_schedule_poll(app_state *app, size_t *enqueued)
{
    return bare_schedule_tick(app->db, &retention, 1, app_now(app), enqueued);
}

bare_status app_schedule_rows(bare_tx *tx, bare_row_callback row, void *context)
{
    return bare_tx_query(tx, "SELECT name,interval_seconds,next_at,last_scheduled_at,missed_runs,overlap_skips"
                             " FROM bare_schedules ORDER BY name LIMIT 64", NULL, 0, row, context);
}

static bare_status print_schedule(const bare_row *row, void *context)
{
    (void)context;
    bare_str name = bare_row_get(row, 0).bytes;
    bare_value last = bare_row_get(row, 3);
    char previous[24] = "-";
    if (last.type != BARE_NULL) snprintf(previous, sizeof(previous), "%" PRId64, last.i64);
    return printf("%.*s\t%" PRId64 "\t%" PRId64 "\t%s\t%" PRId64 "\t%" PRId64 "\n", (int)name.len, name.data,
                  bare_row_get(row, 1).i64, bare_row_get(row, 2).i64, previous,
                  bare_row_get(row, 4).i64, bare_row_get(row, 5).i64) < 0 ? BARE_IO : BARE_OK;
}

bare_status app_schedule_status(bare_tx *tx, void *context)
{
    (void)context;
    return app_schedule_rows(tx, print_schedule, NULL);
}
