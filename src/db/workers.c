#include "bare_jobs.h"

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

struct bare_worker_control {
    bare_workers *set;
    const bare_worker_task *task; /* NULL on job threads. */
    pthread_t thread;
};

struct bare_workers {
    bare_workers_options options;
    pthread_mutex_t mutex;
    pthread_cond_t wake, done; /* Stop wakes sleepers. Exiting threads signal done. */
    atomic_bool stopping;
    unsigned running, threads;
    bare_worker_control controls[];
};

static struct timespec deadline_after(unsigned ms)
{
    struct timespec at;
    clock_gettime(CLOCK_MONOTONIC, &at);
    at.tv_sec += ms / 1000;
    at.tv_nsec += (long)(ms % 1000) * 1000000;
    if (at.tv_nsec >= 1000000000) {
        ++at.tv_sec;
        at.tv_nsec -= 1000000000;
    }
    return at;
}

static void pause_unless_stopping(bare_workers *set, unsigned ms)
{
    struct timespec at = deadline_after(ms);
    pthread_mutex_lock(&set->mutex);
    while (!atomic_load(&set->stopping) && pthread_cond_timedwait(&set->wake, &set->mutex, &at) != ETIMEDOUT) {}
    pthread_mutex_unlock(&set->mutex);
}

static void finish(bare_workers *set)
{
    pthread_mutex_lock(&set->mutex);
    --set->running;
    pthread_cond_signal(&set->done);
    pthread_mutex_unlock(&set->mutex);
}

static const bare_job_handler *handler_for(const bare_workers_options *options, const char *kind)
{
    for (size_t i = 0; i < options->handler_count; ++i)
        if (!strcmp(options->handlers[i].kind, kind)) return &options->handlers[i];
    return NULL;
}

static void *job_thread(void *argument)
{
    bare_worker_control *control = argument;
    bare_workers *set = control->set;
    const bare_workers_options *options = &set->options;
    pthread_setname_np(pthread_self(), "bare-jobs");
    while (!atomic_load(&set->stopping)) {
        bare_job job;
        if (bare_job_claim(options->db, options->clock.now(options->clock.context), options->lease_seconds,
                           &job) != BARE_OK) {
            pause_unless_stopping(set, options->poll_ms);
            continue;
        }
        const bare_job_handler *handler = handler_for(options, job.kind);
        bare_status status = handler ? handler->run(options->context, &job, control) : BARE_INVALID;
        int64_t now = options->clock.now(options->clock.context);
        /* A lost lease returns BARE_CONFLICT. The newer delivery owns the job. */
        if (status == BARE_OK) bare_job_ack(options->db, now, &job);
        else bare_job_fail(options->db, now, &job);
    }
    finish(set);
    return NULL;
}

static void *task_thread(void *argument)
{
    bare_worker_control *control = argument;
    bare_workers *set = control->set;
    if (control->task->name) {
        char name[16] = {0};
        strncpy(name, control->task->name, sizeof(name) - 1);
        pthread_setname_np(pthread_self(), name);
    }
    while (!atomic_load(&set->stopping)) {
        control->task->run(set->options.context, control);
        pause_unless_stopping(set, control->task->interval_ms);
    }
    finish(set);
    return NULL;
}

static bool valid(const bare_workers_options *options)
{
    if (options->job_threads > 8 || options->lease_seconds > 86400 || options->poll_ms > 60000 ||
        options->task_count > 16 || (options->task_count && !options->tasks) ||
        !(options->job_threads + options->task_count)) return false;
    if (options->job_threads &&
        (!options->db || !options->handler_count || options->handler_count > 64 || !options->handlers))
        return false;
    for (size_t i = 0; options->job_threads && i < options->handler_count; ++i) {
        const bare_job_handler *handler = &options->handlers[i];
        if (!handler->kind || !*handler->kind || strlen(handler->kind) > 64 || !handler->run) return false;
    }
    for (size_t i = 0; i < options->task_count; ++i) {
        const bare_worker_task *task = &options->tasks[i];
        if (!task->run || !task->interval_ms || task->interval_ms > 86400000) return false;
    }
    return true;
}

static void release(bare_workers *set)
{
    for (unsigned i = 0; i < set->threads; ++i) pthread_join(set->controls[i].thread, NULL);
    pthread_cond_destroy(&set->done);
    pthread_cond_destroy(&set->wake);
    pthread_mutex_destroy(&set->mutex);
    free(set);
}

bare_status bare_workers_start(const bare_workers_options *options, bare_workers **out)
{
    if (!out) return BARE_INVALID;
    *out = NULL;
    if (!options || !valid(options)) return BARE_INVALID;
    size_t count = options->job_threads + options->task_count;
    bare_workers *set = calloc(1, sizeof(*set) + count * sizeof(*set->controls));
    if (!set) return BARE_INTERNAL;
    set->options = *options;
    if (!set->options.lease_seconds) set->options.lease_seconds = 60;
    if (!set->options.poll_ms) set->options.poll_ms = 1000;
    if (!set->options.clock.now) set->options.clock = (bare_clock){bare_clock_system, NULL};
    pthread_condattr_t monotonic;
    if (pthread_condattr_init(&monotonic)) {
        free(set);
        return BARE_INTERNAL;
    }
    bool ready = !pthread_condattr_setclock(&monotonic, CLOCK_MONOTONIC) &&
        !pthread_mutex_init(&set->mutex, NULL);
    if (ready && pthread_cond_init(&set->wake, &monotonic)) {
        pthread_mutex_destroy(&set->mutex);
        ready = false;
    }
    if (ready && pthread_cond_init(&set->done, &monotonic)) {
        pthread_cond_destroy(&set->wake);
        pthread_mutex_destroy(&set->mutex);
        ready = false;
    }
    pthread_condattr_destroy(&monotonic);
    if (!ready) {
        free(set);
        return BARE_INTERNAL;
    }
    pthread_mutex_lock(&set->mutex);
    for (; set->threads < count; ++set->threads) {
        bare_worker_control *control = &set->controls[set->threads];
        bool job = set->threads < options->job_threads;
        *control = (bare_worker_control){.set = set,
            .task = job ? NULL : &options->tasks[set->threads - options->job_threads]};
        if (pthread_create(&control->thread, NULL, job ? job_thread : task_thread, control)) break;
        ++set->running;
    }
    bool started = set->threads == count;
    if (!started) {
        atomic_store(&set->stopping, true);
        pthread_cond_broadcast(&set->wake);
    }
    pthread_mutex_unlock(&set->mutex);
    if (!started) {
        release(set);
        return BARE_INTERNAL;
    }
    *out = set;
    return BARE_OK;
}

bool bare_workers_stopping(const bare_worker_control *control)
{
    return !control || atomic_load(&control->set->stopping);
}

bare_status bare_workers_stop(bare_workers *set, unsigned wait_ms)
{
    if (!set) return BARE_INVALID;
    struct timespec at = deadline_after(wait_ms);
    pthread_mutex_lock(&set->mutex);
    atomic_store(&set->stopping, true);
    pthread_cond_broadcast(&set->wake);
    while (set->running && pthread_cond_timedwait(&set->done, &set->mutex, &at) != ETIMEDOUT) {}
    bool stopped = !set->running;
    pthread_mutex_unlock(&set->mutex);
    if (!stopped) return BARE_DEADLINE;
    release(set);
    return BARE_OK;
}
