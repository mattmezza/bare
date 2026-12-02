#include "bare_trace.h"
#include "internal.h"

#include <openssl/rand.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { EXPORT_BATCH = 24 };

struct bare_tracer {
    bare_tracer_options options;
    pthread_t thread;
    pthread_mutex_t mutex;
    pthread_cond_t changed;
    bare_span_record *queue;
    size_t head, count;
    bool active, closed;
    atomic_uint_fast64_t exported, dropped, failed;
};

static void *export_spans(void *context)
{
    bare_tracer *tracer = context;
    bare_span_record batch[EXPORT_BATCH];
    pthread_mutex_lock(&tracer->mutex);
    while (!tracer->closed) {
        if (!tracer->count) {
            pthread_cond_wait(&tracer->changed, &tracer->mutex);
            continue;
        }
        size_t count = tracer->count < EXPORT_BATCH ? tracer->count : EXPORT_BATCH;
        for (size_t i = 0; i < count; ++i) {
            batch[i] = tracer->queue[tracer->head];
            tracer->head = (tracer->head + 1) % tracer->options.capacity;
        }
        tracer->count -= count;
        tracer->active = true;
        pthread_mutex_unlock(&tracer->mutex);
        bare_status status = tracer->options.export(tracer->options.context, batch, count);
        if (status == BARE_OK) atomic_fetch_add(&tracer->exported, count);
        else atomic_fetch_add(&tracer->failed, count);
        pthread_mutex_lock(&tracer->mutex);
        tracer->active = false;
        pthread_cond_broadcast(&tracer->changed);
    }
    pthread_mutex_unlock(&tracer->mutex);
    return NULL;
}

static int monotonic_condition(pthread_cond_t *condition)
{
    pthread_condattr_t attr;
    int status = pthread_condattr_init(&attr);
    if (status) return status;
    status = pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    if (!status) status = pthread_cond_init(condition, &attr);
    pthread_condattr_destroy(&attr);
    return status;
}

bare_status bare_tracer_open(const bare_tracer_options *options, bare_tracer **out)
{
    if (!out) return BARE_INVALID;
    *out = NULL;
    if (!options || !options->export || !options->capacity || options->capacity > 512 ||
        options->sample_basis_points > 10000) return BARE_INVALID;
    bare_tracer *tracer = calloc(1, sizeof(*tracer));
    if (!tracer) return BARE_INTERNAL;
    tracer->options = *options;
    tracer->queue = calloc(options->capacity, sizeof(*tracer->queue));
    if (!tracer->queue || pthread_mutex_init(&tracer->mutex, NULL)) goto free_queue;
    if (monotonic_condition(&tracer->changed)) goto free_mutex;
    atomic_init(&tracer->exported, 0);
    atomic_init(&tracer->dropped, 0);
    atomic_init(&tracer->failed, 0);
    if (pthread_create(&tracer->thread, NULL, export_spans, tracer)) goto free_cond;
    *out = tracer;
    return BARE_OK;
free_cond:
    pthread_cond_destroy(&tracer->changed);
free_mutex:
    pthread_mutex_destroy(&tracer->mutex);
free_queue:
    free(tracer->queue);
    free(tracer);
    return BARE_INTERNAL;
}

bare_trace_metrics bare_tracer_metrics(const bare_tracer *tracer)
{
    if (!tracer) return (bare_trace_metrics){0};
    return (bare_trace_metrics){.exported = atomic_load(&tracer->exported), .dropped = atomic_load(&tracer->dropped),
        .failed = atomic_load(&tracer->failed)};
}

bare_status bare_tracer_flush(bare_tracer *tracer, unsigned wait_ms)
{
    if (!tracer) return BARE_OK;
    struct timespec time;
    if (clock_gettime(CLOCK_MONOTONIC, &time)) return BARE_IO;
    time.tv_sec += wait_ms / 1000;
    time.tv_nsec += (long)(wait_ms % 1000) * 1000000;
    time.tv_sec += time.tv_nsec / 1000000000;
    time.tv_nsec %= 1000000000;
    pthread_mutex_lock(&tracer->mutex);
    while (tracer->count || tracer->active) {
        if (pthread_cond_timedwait(&tracer->changed, &tracer->mutex, &time)) {
            pthread_mutex_unlock(&tracer->mutex);
            return BARE_DEADLINE;
        }
    }
    pthread_mutex_unlock(&tracer->mutex);
    return BARE_OK;
}

void bare_tracer_close(bare_tracer *tracer)
{
    if (!tracer) return;
    pthread_mutex_lock(&tracer->mutex);
    tracer->closed = true;
    pthread_cond_signal(&tracer->changed);
    pthread_mutex_unlock(&tracer->mutex);
    pthread_join(tracer->thread, NULL);
    pthread_cond_destroy(&tracer->changed);
    pthread_mutex_destroy(&tracer->mutex);
    free(tracer->queue);
    free(tracer);
}

static bool hex_span(const char *text, size_t length, bool nonzero)
{
    bool present = false;
    for (size_t i = 0; i < length; ++i) {
        char c = text[i];
        if (!(c >= '0' && c <= '9') && !(c >= 'a' && c <= 'f')) return false;
        present |= c != '0';
    }
    return present || !nonzero;
}

bool bare_trace_parse(bare_str value, bare_trace_context *out)
{
    if (!out) return false;
    /* A local copy also permits parsing a view into the output object. */
    bare_trace_context context = {0};
    bool valid = value.data && value.len == 55 && !memcmp(value.data, "00-", 3) &&
        value.data[35] == '-' && value.data[52] == '-' && hex_span(value.data + 3, 32, true) &&
        hex_span(value.data + 36, 16, true) && hex_span(value.data + 53, 2, false);
    if (valid) memcpy(context.traceparent, value.data, sizeof(context.traceparent) - 1);
    *out = context;
    return valid;
}

static uint64_t timestamp(clockid_t clock)
{
    struct timespec time;
    if (clock_gettime(clock, &time) || time.tv_sec < 0 ||
        (uint64_t)time.tv_sec >= UINT64_MAX / UINT64_C(1000000000)) return 0;
    return (uint64_t)time.tv_sec * 1000000000 + (uint64_t)time.tv_nsec;
}

static void to_hex(char *output, const unsigned char *bytes, size_t length)
{
    const char *hex = "0123456789abcdef";
    for (size_t i = 0; i < length; ++i) {
        output[i * 2] = hex[bytes[i] >> 4];
        output[i * 2 + 1] = hex[bytes[i] & 15];
    }
}

bool bare_span_begin(bare_tracer *tracer, const char *name, bare_span_kind kind,
                      bare_trace_context parent, bare_span *out)
{
    if (!out) return false;
    *out = (bare_span){0};
    if (!tracer || !name || !*name || strnlen(name, sizeof(out->record.name)) == sizeof(out->record.name) ||
        (kind != BARE_SPAN_INTERNAL && kind != BARE_SPAN_SERVER && kind != BARE_SPAN_CONSUMER)) return false;
    bool child = strnlen(parent.traceparent, sizeof(parent.traceparent)) == 55 &&
        bare_trace_parse((bare_str){parent.traceparent, 55}, &parent);
    if (child) {
        const char *odd = "13579bdf";
        if (!strchr(odd, parent.traceparent[54])) return false;
    } else if (!tracer->options.sample_basis_points) return false;
    unsigned char ids[24];
    if (RAND_bytes(ids, sizeof(ids)) != 1) return false;
    uint32_t sample = ((uint32_t)ids[0] << 24) | ((uint32_t)ids[1] << 16) | ((uint32_t)ids[2] << 8) | ids[3];
    if (!child && ((uint64_t)sample * 10000 >> 32) >= tracer->options.sample_basis_points) return false;
    strcpy(out->record.name, name);
    out->record.kind = kind;
    out->record.start_unix_ns = timestamp(CLOCK_REALTIME);
    out->monotonic_start = timestamp(CLOCK_MONOTONIC);
    if (!out->record.start_unix_ns || !out->monotonic_start) return false;
    char *traceparent = out->record.context.traceparent;
    memcpy(traceparent, "00-", 3);
    if (child) {
        memcpy(traceparent + 3, parent.traceparent + 3, 32);
        memcpy(out->record.parent_span_id, parent.traceparent + 36, 16);
    } else {
        to_hex(traceparent + 3, ids, 16);
        if (!hex_span(traceparent + 3, 32, true)) traceparent[3] = '1';
    }
    traceparent[35] = '-';
    to_hex(traceparent + 36, ids + 16, 8);
    if (!hex_span(traceparent + 36, 16, true)) traceparent[36] = '1';
    memcpy(traceparent + 52, "-01", 3);
    return true;
}

void bare_span_end(bare_tracer *tracer, bare_span *span, bool failed)
{
    if (!tracer || !span || !span->record.context.traceparent[0]) return;
    uint64_t now = timestamp(CLOCK_MONOTONIC);
    span->record.duration_ns = now > span->monotonic_start ? now - span->monotonic_start : 0;
    span->record.failed = failed;
    if (pthread_mutex_trylock(&tracer->mutex)) {
        atomic_fetch_add(&tracer->dropped, 1);
    } else {
        if (tracer->closed || tracer->count == tracer->options.capacity) {
            atomic_fetch_add(&tracer->dropped, 1);
        } else {
            size_t tail = (tracer->head + tracer->count) % tracer->options.capacity;
            tracer->queue[tail] = span->record;
            ++tracer->count;
            pthread_cond_signal(&tracer->changed);
        }
        pthread_mutex_unlock(&tracer->mutex);
    }
    span->record.context = (bare_trace_context){0};
}

bare_trace_context bare_request_trace(const bare_request *request)
{
    return request && request->span ? request->span->record.context : (bare_trace_context){0};
}

#ifndef BARE_ENABLE_CURL
bare_status bare_otlp_open(const bare_otlp_options *options, bare_tracer **out)
{
    (void)options;
    if (out) *out = NULL;
    return BARE_INVALID;
}
#endif
