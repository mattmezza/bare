#include "jobs.h"

#include <string.h>

enum { MAX_INTERVAL = 366 * 86400, MAX_SCHEDULES = 64 };

typedef struct { int64_t interval, offset, next; bool exists; } schedule_state;

static bare_status read_schedule(const bare_row *row, void *context)
{
    schedule_state *state = context;
    *state = (schedule_state){.interval = bare_row_get(row, 0).i64, .offset = bare_row_get(row, 1).i64,
        .next = bare_row_get(row, 2).i64, .exists = true};
    return BARE_OK;
}

static bool valid_name(bare_str name)
{
    if (!name.data || !name.len || name.len > 64) return false;
    for (size_t i = 0; i < name.len; ++i) {
        char c = name.data[i];
        if (!c || !strchr("abcdefghijklmnopqrstuvwxyz0123456789_-", c)) return false;
    }
    return true;
}

static int64_t first_slot(const bare_schedule_spec *spec, int64_t now)
{
    if (now <= spec->offset_seconds) return spec->offset_seconds;
    int64_t remainder = (now - spec->offset_seconds) % spec->every_seconds;
    return remainder ? now + spec->every_seconds - remainder : now;
}

static bare_status found_active(const bare_row *row, void *context)
{
    (void)row;
    *(bool *)context = true;
    return BARE_OK;
}

static bare_status tick_schedule(bare_tx *tx, const bare_schedule_spec *spec, int64_t now, size_t *enqueued)
{
    schedule_state state = {0};
    const bare_value name[] = {bare_text(spec->name)};
    bare_status status = bare_tx_query(tx,
        "SELECT interval_seconds,offset_seconds,next_at FROM bare_schedules WHERE name=?1",
        name, 1, read_schedule, &state);
    if (status != BARE_OK) return status;
    if (!state.exists) {
        state.next = first_slot(spec, now);
        const bare_value seed[] = {name[0], bare_i64(spec->every_seconds), bare_i64(spec->offset_seconds),
                                   bare_i64(state.next)};
        status = bare_tx_exec(tx, "INSERT INTO bare_schedules(name,interval_seconds,offset_seconds,next_at)"
                                  " VALUES(?1,?2,?3,?4)", seed, 4, NULL);
        if (status != BARE_OK) return status;
    } else if (state.interval != spec->every_seconds || state.offset != spec->offset_seconds) {
        return BARE_CONFLICT;
    }
    if (state.next > now) return BARE_OK;
    int64_t missed = (now - state.next) / spec->every_seconds;
    int64_t due = state.next + missed * spec->every_seconds;
    bool coalesce = spec->overlap == BARE_SCHEDULE_COALESCE;
    if (coalesce) {
        bool active = false;
        status = bare_tx_query(tx, "SELECT 1 FROM bare_jobs WHERE schedule_name=?1"
                                  " AND state IN ('pending','running')", name, 1, found_active, &active);
        if (status != BARE_OK) return status;
        if (active) {
            const bare_value skip[] = {name[0], bare_i64(due + spec->every_seconds), bare_i64(missed + 1)};
            return bare_tx_exec(tx, "UPDATE bare_schedules SET next_at=?2,overlap_skips=overlap_skips+?3"
                                    " WHERE name=?1", skip, 3, NULL);
        }
    }
    bare_job_input job = spec->job;
    job.available_at = due;
    status = bare_job_enqueue_scheduled(tx, &job, coalesce ? spec->name : (bare_str){0});
    if (status != BARE_OK) return status;
    const bare_value advance[] = {name[0], bare_i64(due + spec->every_seconds), bare_i64(due), bare_i64(missed)};
    status = bare_tx_exec(tx, "UPDATE bare_schedules SET next_at=?2,last_scheduled_at=?3,missed_runs=missed_runs+?4"
                              " WHERE name=?1", advance, 4, NULL);
    if (status == BARE_OK) ++*enqueued;
    return status;
}

typedef struct { const bare_schedule_spec *specs; size_t count, enqueued; int64_t now; } schedule_tick;

static bare_status tick_all(bare_tx *tx, void *context)
{
    schedule_tick *tick = context;
    for (size_t i = 0; i < tick->count; ++i) {
        bare_status status = tick_schedule(tx, &tick->specs[i], tick->now, &tick->enqueued);
        if (status != BARE_OK) return status;
    }
    return BARE_OK;
}

bare_status bare_schedule_tick(bare_db *db, const bare_schedule_spec *specs, size_t count,
                               int64_t now, size_t *enqueued)
{
    if (enqueued) *enqueued = 0;
    if (!db || !specs || !count || count > MAX_SCHEDULES || now < 0 || now > INT64_MAX - MAX_INTERVAL)
        return BARE_INVALID;
    for (size_t i = 0; i < count; ++i) {
        const bare_schedule_spec *spec = &specs[i];
        bare_job_input job = spec->job;
        job.available_at = 0;
        if (!valid_name(spec->name) || !spec->every_seconds || spec->every_seconds > MAX_INTERVAL ||
            spec->offset_seconds >= spec->every_seconds ||
            (spec->overlap != BARE_SCHEDULE_ALLOW_OVERLAP && spec->overlap != BARE_SCHEDULE_COALESCE) ||
            !bare_job_input_valid(&job)) return BARE_INVALID;
        for (size_t j = 0; j < i; ++j) {
            bare_str other = specs[j].name;
            if (other.len == spec->name.len && !memcmp(other.data, spec->name.data, other.len)) return BARE_INVALID;
        }
    }
    schedule_tick tick = {.specs = specs, .count = count, .now = now};
    bare_status status = bare_db_write(db, NULL, tick_all, &tick);
    if (status == BARE_OK && enqueued) *enqueued = tick.enqueued;
    return status;
}
