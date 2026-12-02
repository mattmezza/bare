#include "bare_log.h"

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <yyjson.h>

enum { LOG_FIELDS = 12, LOG_TEXT = 160 };

typedef struct {
    char name[49];
    bare_log_field field;
    char text[LOG_TEXT];
} stored_field;

typedef struct {
    uint64_t unix_ns, request_id;
    char name[65];
    bare_trace_context trace;
    bare_log_level level;
    size_t count;
    stored_field fields[LOG_FIELDS];
} stored_log;

struct bare_logger {
    bare_logger_options options;
    char service[97];
    pthread_t thread;
    pthread_mutex_t mutex;
    pthread_cond_t changed;
    stored_log *queue;
    size_t head, count;
    bool closing, finished;
    atomic_uint_fast64_t written, dropped, failed;
};

static bool valid_name(const char *name, size_t capacity)
{
    if (!name || !*name) return false;
    for (size_t i = 0; i < capacity; ++i) {
        char c = name[i];
        if (!c) return true;
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.')) return false;
    }
    return false;
}

static bool add_field(yyjson_mut_doc *doc, yyjson_mut_val *object, const bare_log_field *field)
{
    const char *name = field->name;
    switch (field->type) {
    case BARE_LOG_SIGNED: return yyjson_mut_obj_add_sint(doc, object, name, field->value.integer);
    case BARE_LOG_UNSIGNED: return yyjson_mut_obj_add_uint(doc, object, name, field->value.count);
    case BARE_LOG_BOOLEAN: return yyjson_mut_obj_add_bool(doc, object, name, field->value.boolean);
    case BARE_LOG_STRING: return yyjson_mut_obj_add_strn(doc, object, name,
        field->value.text.data, field->value.text.len);
    }
    return false;
}

static bool format_time(uint64_t ns, char value[31])
{
    time_t seconds = (time_t)(ns / UINT64_C(1000000000));
    struct tm utc;
    return gmtime_r(&seconds, &utc) && strftime(value, 21, "%Y-%m-%dT%H:%M:%S", &utc) == 19 &&
        snprintf(value + 19, 12, ".%09uZ", (unsigned)(ns % UINT64_C(1000000000))) == 11;
}

static bare_status stderr_json(void *context, const bare_log_record *record)
{
    (void)context;
    static const char *const levels[] = {"DEBUG", "INFO", "WARN", "ERROR"};
    const bare_log_event *event = &record->event;
    char timestamp[31];
    if (!format_time(record->unix_ns, timestamp)) return BARE_IO;
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *root = doc ? yyjson_mut_obj(doc) : NULL;
    if (!root) {
        yyjson_mut_doc_free(doc);
        return BARE_INTERNAL;
    }
    yyjson_mut_doc_set_root(doc, root);
    bool ok = yyjson_mut_obj_add_str(doc, root, "timestamp", timestamp) &&
        yyjson_mut_obj_add_str(doc, root, "severity", levels[event->level]) &&
        yyjson_mut_obj_add_str(doc, root, "service_name", record->service_name) &&
        yyjson_mut_obj_add_str(doc, root, "event", event->name);
    if (ok && event->request_id) ok = yyjson_mut_obj_add_uint(doc, root, "request_id", event->request_id);
    if (ok && event->trace.traceparent[0]) {
        const char *parent = event->trace.traceparent;
        ok = yyjson_mut_obj_add_strn(doc, root, "trace_id", parent + 3, 32) &&
             yyjson_mut_obj_add_strn(doc, root, "span_id", parent + 36, 16);
    }
    for (size_t i = 0; ok && i < event->field_count; ++i) ok = add_field(doc, root, &event->fields[i]);
    size_t length = 0;
    char *line = ok ? yyjson_mut_write(doc, YYJSON_WRITE_NEWLINE_AT_END, &length) : NULL;
    yyjson_mut_doc_free(doc);
    if (!line) return BARE_INTERNAL;
    if (length > 4096) {
        free(line);
        return BARE_TOO_LARGE;
    }
    size_t written = 0;
    while (written < length) {
        ssize_t count = write(STDERR_FILENO, line + written, length - written);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        written += (size_t)count;
    }
    free(line);
    return written == length ? BARE_OK : BARE_IO;
}

static bare_status deliver(bare_logger *logger, const stored_log *stored)
{
    bare_log_field fields[LOG_FIELDS];
    for (size_t i = 0; i < stored->count; ++i) {
        fields[i] = stored->fields[i].field;
        fields[i].name = stored->fields[i].name;
        if (fields[i].type == BARE_LOG_STRING) fields[i].value.text.data = stored->fields[i].text;
    }
    const bare_log_record record = {.unix_ns = stored->unix_ns, .service_name = logger->service,
        .event = {.name = stored->name, .level = stored->level, .fields = fields,
            .field_count = stored->count, .request_id = stored->request_id, .trace = stored->trace}};
    return logger->options.sink(logger->options.context, &record);
}

static void *consume(void *context)
{
    bare_logger *logger = context;
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &signals, NULL);
    pthread_mutex_lock(&logger->mutex);
    while (logger->count || !logger->closing) {
        if (!logger->count) {
            pthread_cond_wait(&logger->changed, &logger->mutex);
            continue;
        }
        stored_log record = logger->queue[logger->head];
        logger->head = (logger->head + 1) % logger->options.capacity;
        --logger->count;
        pthread_mutex_unlock(&logger->mutex);
        if (deliver(logger, &record) == BARE_OK) atomic_fetch_add_explicit(&logger->written, 1, memory_order_relaxed);
        else atomic_fetch_add_explicit(&logger->failed, 1, memory_order_relaxed);
        pthread_mutex_lock(&logger->mutex);
    }
    logger->finished = true;
    pthread_cond_broadcast(&logger->changed);
    pthread_mutex_unlock(&logger->mutex);
    return NULL;
}

bare_status bare_logger_open(const bare_logger_options *options, bare_logger **out)
{
    if (!out) return BARE_INVALID;
    *out = NULL;
    bare_logger_options config = options ? *options : (bare_logger_options){0};
    const char *service = config.service_name ? config.service_name : "bare";
    if (!valid_name(service, 97) || config.capacity > 128 ||
        (unsigned)config.minimum > BARE_LOG_ERROR) return BARE_INVALID;
    if (!config.capacity) config.capacity = 32;
    if (!config.sink) config.sink = stderr_json;
    bare_logger *logger = calloc(1, sizeof(*logger));
    if (!logger) return BARE_INTERNAL;
    strcpy(logger->service, service);
    config.service_name = logger->service;
    logger->options = config;
    logger->queue = calloc(config.capacity, sizeof(*logger->queue));
    if (!logger->queue || pthread_mutex_init(&logger->mutex, NULL)) goto free_queue;
    pthread_condattr_t attr;
    if (pthread_condattr_init(&attr)) goto free_mutex;
    int status = pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    if (!status) status = pthread_cond_init(&logger->changed, &attr);
    pthread_condattr_destroy(&attr);
    if (status) goto free_mutex;
    atomic_init(&logger->written, 0);
    atomic_init(&logger->dropped, 0);
    atomic_init(&logger->failed, 0);
    if (pthread_create(&logger->thread, NULL, consume, logger)) goto free_condition;
    *out = logger;
    return BARE_OK;
free_condition:
    pthread_cond_destroy(&logger->changed);
free_mutex:
    pthread_mutex_destroy(&logger->mutex);
free_queue:
    free(logger->queue);
    free(logger);
    return BARE_INTERNAL;
}

static bool copy_field(stored_field *target, const bare_log_field *field)
{
    static const char *const reserved[] = {"timestamp", "severity", "service_name", "event", "request_id", "trace_id", "span_id"};
    if (!valid_name(field->name, sizeof(target->name)) || (unsigned)field->type > BARE_LOG_STRING) return false;
    for (size_t i = 0; i < sizeof(reserved) / sizeof(*reserved); ++i) {
        if (!strcmp(reserved[i], field->name)) return false;
    }
    strcpy(target->name, field->name);
    target->field = *field;
    target->field.name = NULL;
    if (field->type == BARE_LOG_STRING) {
        bare_str value = field->value.text;
        if (value.len > sizeof(target->text) || (value.len && !value.data)) return false;
        if (value.len) memcpy(target->text, value.data, value.len);
        target->field.value.text.data = NULL;
    }
    return true;
}

bare_status bare_log_write(bare_logger *logger, const bare_log_event *event)
{
    if (!logger) return BARE_OK;
    if (!event || (unsigned)event->level > BARE_LOG_ERROR) return BARE_INVALID;
    if (event->level < logger->options.minimum) return BARE_OK;
    stored_log stored = {.request_id = event->request_id, .level = event->level, .count = event->field_count};
    if (!valid_name(event->name, sizeof(stored.name)) || stored.count > LOG_FIELDS ||
        (stored.count && !event->fields)) return BARE_INVALID;
    strcpy(stored.name, event->name);
    for (size_t i = 0; i < stored.count; ++i) {
        if (!copy_field(&stored.fields[i], &event->fields[i])) return BARE_INVALID;
        for (size_t j = 0; j < i; ++j) {
            if (!strcmp(stored.fields[j].name, stored.fields[i].name)) return BARE_INVALID;
        }
    }
    if (event->trace.traceparent[0] &&
        (event->trace.traceparent[55] || !bare_trace_parse((bare_str){event->trace.traceparent, 55}, &stored.trace)))
        return BARE_INVALID;
    struct timespec now;
    if (clock_gettime(CLOCK_REALTIME, &now) || now.tv_sec < 0 ||
        (uint64_t)now.tv_sec >= UINT64_MAX / UINT64_C(1000000000)) return BARE_IO;
    stored.unix_ns = (uint64_t)now.tv_sec * UINT64_C(1000000000) + (uint64_t)now.tv_nsec;
    pthread_mutex_lock(&logger->mutex);
    if (!logger->closing && logger->count < logger->options.capacity) {
        size_t tail = (logger->head + logger->count) % logger->options.capacity;
        logger->queue[tail] = stored;
        ++logger->count;
        pthread_cond_signal(&logger->changed);
        pthread_mutex_unlock(&logger->mutex);
        return BARE_OK;
    }
    pthread_mutex_unlock(&logger->mutex);
    atomic_fetch_add_explicit(&logger->dropped, 1, memory_order_relaxed);
    return BARE_BUSY;
}

bare_log_metrics bare_logger_metrics(const bare_logger *logger)
{
    if (!logger) return (bare_log_metrics){0};
    return (bare_log_metrics){.written = atomic_load_explicit(&logger->written, memory_order_relaxed),
        .dropped = atomic_load_explicit(&logger->dropped, memory_order_relaxed),
        .failed = atomic_load_explicit(&logger->failed, memory_order_relaxed)};
}

bare_status bare_logger_close(bare_logger *logger, unsigned wait_ms)
{
    if (!logger) return BARE_OK;
    struct timespec until;
    if (clock_gettime(CLOCK_MONOTONIC, &until)) return BARE_IO;
    until.tv_sec += wait_ms / 1000;
    until.tv_nsec += (long)(wait_ms % 1000) * 1000000;
    until.tv_sec += until.tv_nsec / 1000000000;
    until.tv_nsec %= 1000000000;
    pthread_mutex_lock(&logger->mutex);
    logger->closing = true;
    pthread_cond_signal(&logger->changed);
    while (!logger->finished) {
        int status = pthread_cond_timedwait(&logger->changed, &logger->mutex, &until);
        if (status && !logger->finished) {
            pthread_mutex_unlock(&logger->mutex);
            return status == ETIMEDOUT ? BARE_DEADLINE : BARE_INTERNAL;
        }
    }
    pthread_mutex_unlock(&logger->mutex);
    pthread_join(logger->thread, NULL);
    pthread_cond_destroy(&logger->changed);
    pthread_mutex_destroy(&logger->mutex);
    free(logger->queue);
    free(logger);
    return BARE_OK;
}
