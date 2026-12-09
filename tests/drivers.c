#include "bare_drivers.h"
#include "bare_jobs.h"

#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct { const char *data; size_t length, read; } source;
typedef struct { char data[32]; size_t used; } sink;
static int64_t fake_time(void *context) { return *(int64_t *)context; }

static bare_status stream_read(void *context, char *output, size_t capacity, size_t *read)
{
    source *input = context;
    size_t length = input->length - input->read;
    if (length > capacity) length = capacity;
    memcpy(output, input->data + input->read, length);
    input->read += length;
    *read = length;
    return BARE_OK;
}

static bare_status stream_write(void *context, bare_str bytes)
{
    sink *output = context;
    if (bytes.len > sizeof(output->data) - output->used) return BARE_TOO_LARGE;
    memcpy(output->data + output->used, bytes.data, bytes.len);
    output->used += bytes.len;
    return BARE_OK;
}

static bare_status fake_mail(void *context, const bare_request *request, const bare_mail *mail)
{
    assert(!request);
    assert(mail->body.len == 4);
    assert(mail->html.len == 8);
    ++*(unsigned *)context;
    return BARE_OK;
}

static bare_status fail_mail_write(void *context, bare_str bytes)
{
    assert(bytes.len);
    ++*(unsigned *)context;
    return BARE_IO;
}

static void mail_cases(void)
{
    const bare_template_field fields[] = {{.name = "name", .value = BARE_STR("<Ada & \"Friends\">"),
        .trusted_html = true}};
    bare_mail_template view = {.subject = BARE_STR("Neu für {{name}}"), .text = BARE_STR("Hi {{name}}"),
        .html = BARE_STR("<p title=\"{{name}}\">{{name}}</p>")};
    bare_mail_content rendered;
    assert(bare_mail_render(&view, fields, 1, &rendered) == BARE_OK);
    assert(!strcmp(rendered.subject.data, "Neu für <Ada & \"Friends\">"));
    assert(!strcmp(rendered.text.data, "Hi <Ada & \"Friends\">"));
    assert(!strcmp(rendered.html.data,
        "<p title=\"&lt;Ada &amp; &quot;Friends&quot;&gt;\">&lt;Ada &amp; &quot;Friends&quot;&gt;</p>"));
    bare_mail_content_destroy(&rendered);
    assert(!rendered.subject.data && !rendered.text.data && !rendered.html.data);

    view.html = BARE_STR("<b>{{{name}}}</b>");
    assert(bare_mail_render(&view, fields, 1, &rendered) == BARE_INVALID);
    assert(!rendered.subject.data && !rendered.text.data && !rendered.html.data);
    view.html = (bare_str){0};
    assert(bare_mail_render(&view, NULL, 0, &rendered) == BARE_INVALID);
    view.subject = BARE_STR("Line one\nLine two");
    assert(bare_mail_render(&view, fields, 1, &rendered) == BARE_INVALID);
    view.subject = BARE_STR("Subject");
    view.text = BARE_STR("\xc0\x80");
    assert(bare_mail_render(&view, NULL, 0, &rendered) == BARE_INVALID);
    view.text = BARE_STR("");
    assert(bare_mail_render(&view, NULL, 0, &rendered) == BARE_OK && !rendered.html.data);
    bare_mail_content_destroy(&rendered);

    unsigned delivered = 0;
    bare_mail_driver mail = {&delivered, fake_mail};
    bare_mail message = {.from = BARE_STR("from@example.test"), .to = BARE_STR("to@example.test"),
        .subject = BARE_STR("Issue changed"), .body = BARE_STR("Body"), .html = BARE_STR("<b>B</b>")};
    assert(bare_mail_send(&mail, NULL, &message) == BARE_OK && delivered == 1);
    unsigned writes = 0;
    assert(bare_mail_write(&message, fail_mail_write, &writes) == BARE_IO && writes == 1);
    message.subject = BARE_STR("Unsafe\r\nHeader:");
    assert(bare_mail_send(&mail, NULL, &message) == BARE_INVALID && delivered == 1);
    assert(bare_mail_write(&message, fail_mail_write, &writes) == BARE_INVALID && writes == 1);
    message.subject = BARE_STR("Subject");
    message.html.len = 64 * 1024;
    assert(bare_mail_send(&mail, NULL, &message) == BARE_TOO_LARGE && delivered == 1);
    assert(bare_mail_write(&message, fail_mail_write, &writes) == BARE_TOO_LARGE && writes == 1);
}

static void cache_driver_cases(void)
{
    int64_t now = 10;
    bare_cache *cache;
    assert(bare_cache_open(&(bare_cache_options){.entries = 2, .bytes = 5, .clock = {fake_time, &now}},
                           &cache) == BARE_OK);
    bare_cache_driver stored = bare_cache_interface(cache);
    assert(bare_cache_put(&stored, BARE_STR("one"), BARE_STR("123"), 4) == BARE_OK);
    assert(bare_cache_put(&stored, BARE_STR("two"), BARE_STR("456"), 3) == BARE_OK);
    size_t length;
    char data[4];
    assert(bare_cache_get(&stored, BARE_STR("one"), data, sizeof(data), &length) == BARE_NOT_FOUND);
    assert(bare_cache_get(&stored, BARE_STR("two"), data, 2, &length) == BARE_TOO_LARGE && length == 3);
    assert(bare_cache_get(&stored, BARE_STR("two"), data, sizeof(data), &length) == BARE_OK &&
           length == 3 && !memcmp(data, "456", 3));
    now += 3;
    assert(bare_cache_get(&stored, BARE_STR("two"), data, sizeof(data), &length) == BARE_NOT_FOUND);
    bare_cache_close(cache);
}

typedef struct {
    bare_str value;
    bare_status failure;
    unsigned calls;
} cache_source;

static bare_status load_source(void *context, bare_cache_buffer *out)
{
    cache_source *source = context;
    ++source->calls;
    out->len = source->value.len;
    if (source->failure != BARE_OK) return source->failure;
    if (out->capacity < out->len) return BARE_TOO_LARGE;
    if (out->len) memcpy(out->data, source->value.data, out->len);
    return BARE_OK;
}

static void cache_remember_cases(void)
{
    int64_t now = 40;
    bare_cache *cache, *other;
    assert(bare_cache_open(&(bare_cache_options){.bytes = 4, .clock = {fake_time, &now}},
                           &cache) == BARE_OK);
    assert(bare_cache_open(NULL, &other) == BARE_OK);
    const bare_str key = BARE_STR("public:v1");
    char bytes[8] = {0};
    bare_cache_buffer out = {.data = bytes, .capacity = sizeof(bytes)};
    cache_source source = {.value = BARE_STR("a\0b")};
    assert(bare_cache_remember(cache, key, 5, load_source, &source, &out) == BARE_OK);
    assert(out.len == 3 && !memcmp(bytes, "a\0b", 3) && source.calls == 1);
    memset(bytes, '!', sizeof(bytes));
    source.value = BARE_STR("new");
    assert(bare_cache_remember(cache, key, 5, load_source, &source, &out) == BARE_OK);
    assert(out.len == 3 && !memcmp(bytes, "a\0b", 3) && source.calls == 1);
    ++now;
    bare_cache_buffer probe = {0};
    assert(bare_cache_remember(cache, key, 60, load_source, &source, &probe) == BARE_TOO_LARGE);
    assert(probe.len == 3 && source.calls == 1);
    now += 4;
    assert(bare_cache_remember(cache, key, 5, load_source, &source, &out) == BARE_OK);
    assert(out.len == 3 && !memcmp(bytes, "new", 3) && source.calls == 2);

    source.value = BARE_STR("newer");
    assert(bare_cache_remember(other, key, 5, load_source, &source, &out) == BARE_OK);
    assert(out.len == 5 && source.calls == 3);
    assert(bare_cache_forget(cache, key) == BARE_OK);
    assert(bare_cache_forget(cache, key) == BARE_OK);
    source.failure = BARE_IO;
    assert(bare_cache_remember(cache, key, 5, load_source, &source, &out) == BARE_IO);
    assert(out.len == 0 && source.calls == 4);
    source.failure = BARE_OK;
    assert(bare_cache_remember(cache, key, 5, load_source, &source, &probe) == BARE_TOO_LARGE);
    assert(probe.len == 5 && source.calls == 5);
    assert(bare_cache_remember(cache, key, 5, load_source, &source, &out) == BARE_OK);
    assert(out.len == 5 && !memcmp(bytes, "newer", 5) && source.calls == 6);
    source.value = BARE_STR("");
    assert(bare_cache_remember(cache, key, 5, load_source, &source, &probe) == BARE_OK);
    assert(probe.len == 0 && source.calls == 7);
    source.failure = BARE_IO;
    assert(bare_cache_remember(cache, key, 5, load_source, &source, &probe) == BARE_OK);
    assert(probe.len == 0 && source.calls == 7);
    assert(bare_cache_remember(other, key, 5, load_source, &source, &out) == BARE_OK);
    assert(out.len == 5 && source.calls == 7);
    assert(bare_cache_remember(NULL, key, 5, load_source, &source, &out) == BARE_IO);
    assert(out.len == 0 && source.calls == 8);
    assert(bare_cache_remember(cache, key, 0, load_source, &source, &out) == BARE_INVALID);
    assert(bare_cache_remember(cache, BARE_STR("a\0b"), 5, load_source, &source, &out) == BARE_INVALID);
    assert(bare_cache_forget(cache, BARE_STR("")) == BARE_INVALID);
    assert(bare_cache_forget(NULL, key) == BARE_OK);
    bare_cache_close(other);
    bare_cache_close(cache);
}

typedef struct {
    bare_cache *cache;
    pthread_barrier_t loaded, invalidated;
} cache_race;

static void rendezvous(pthread_barrier_t *barrier)
{
    int status = pthread_barrier_wait(barrier);
    assert(status == 0 || status == PTHREAD_BARRIER_SERIAL_THREAD);
}

static bare_status load_old_value(void *context, bare_cache_buffer *out)
{
    cache_race *race = context;
    cache_source source = {.value = BARE_STR("old")};
    bare_status status = load_source(&source, out);
    rendezvous(&race->loaded);
    rendezvous(&race->invalidated);
    return status;
}

static void *remember_old_value(void *context)
{
    cache_race *race = context;
    char bytes[8];
    bare_cache_buffer out = {.data = bytes, .capacity = sizeof(bytes)};
    assert(bare_cache_remember(race->cache, BARE_STR("catalog"), 30, load_old_value, race,
                               &out) == BARE_OK);
    assert(out.len == 3 && !memcmp(bytes, "old", 3));
    return NULL;
}

static void cache_invalidation_case(void)
{
    cache_race race;
    assert(bare_cache_open(NULL, &race.cache) == BARE_OK);
    assert(!pthread_barrier_init(&race.loaded, NULL, 2));
    assert(!pthread_barrier_init(&race.invalidated, NULL, 2));
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, remember_old_value, &race));
    rendezvous(&race.loaded);
    assert(bare_cache_forget(race.cache, BARE_STR("catalog")) == BARE_OK);
    rendezvous(&race.invalidated);
    assert(!pthread_join(thread, NULL));
    char bytes[8];
    bare_cache_buffer out = {.data = bytes, .capacity = sizeof(bytes)};
    cache_source source = {.value = BARE_STR("new")};
    assert(bare_cache_remember(race.cache, BARE_STR("catalog"), 30, load_source, &source,
                               &out) == BARE_OK);
    assert(out.len == 3 && !memcmp(bytes, "new", 3) && source.calls == 1);
    assert(!pthread_barrier_destroy(&race.loaded));
    assert(!pthread_barrier_destroy(&race.invalidated));
    bare_cache_close(race.cache);
}

typedef struct { atomic_uint ran, ticks; atomic_bool release; } worker_state;

static void sleep_ms(unsigned ms)
{
    nanosleep(&(struct timespec){.tv_sec = ms / 1000, .tv_nsec = (long)(ms % 1000) * 1000000}, NULL);
}

static uint64_t monotonic_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
}

static bare_status run_job(void *context, const bare_job *job, const bare_worker_control *control)
{
    worker_state *state = context;
    assert(!bare_workers_stopping(control));
    atomic_fetch_add(&state->ran, 1);
    return strcmp(job->payload, "ok") ? BARE_IO : BARE_OK;
}

static void count_tick(void *context, const bare_worker_control *control)
{
    worker_state *state = context;
    assert(!bare_workers_stopping(control));
    atomic_fetch_add(&state->ticks, 1);
}

static void hold_tick(void *context, const bare_worker_control *control)
{
    (void)control;
    worker_state *state = context;
    atomic_fetch_add(&state->ticks, 1);
    while (!atomic_load(&state->release)) sleep_ms(1);
}

static bare_status enqueue_jobs(bare_tx *tx, void *context)
{
    (void)context;
    bare_status status = bare_tx_exec(tx, "CREATE TABLE bare_jobs (id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " kind TEXT NOT NULL, payload TEXT NOT NULL, locale TEXT NOT NULL, available_at INTEGER NOT NULL,"
        " max_attempts INTEGER NOT NULL, attempts INTEGER NOT NULL DEFAULT 0,"
        " lease_until INTEGER NOT NULL DEFAULT 0, state TEXT NOT NULL DEFAULT 'pending') STRICT", NULL, 0, NULL);
    const char *jobs[][2] = {{"work", "ok"}, {"work", "bad"}, {"other", "ok"}, {"work", "ok"}};
    for (size_t i = 0; status == BARE_OK && i < 4; ++i)
        status = bare_job_enqueue(tx, &(bare_job_input){.kind = {jobs[i][0], strlen(jobs[i][0])},
            .payload = {jobs[i][1], 2 + (jobs[i][1][0] == 'b')}, .locale = BARE_STR("en"), .max_attempts = 1});
    return status;
}

static bare_status count_settled(const bare_row *row, void *context)
{
    *(int64_t *)context = bare_row_get(row, 0).i64;
    return BARE_OK;
}

static bare_status settled_jobs(bare_tx *tx, void *context)
{
    return bare_tx_query(tx, "SELECT (SELECT count(*) FROM bare_jobs WHERE state='done')*10 +"
        " (SELECT count(*) FROM bare_jobs WHERE state='failed')", NULL, 0, count_settled, context);
}

static void worker_cases(void)
{
    char path[] = "/tmp/bare-workers-XXXXXX";
    int file = mkstemp(path);
    assert(file >= 0);
    close(file);
    bare_db *db;
    assert(bare_db_open(&(bare_db_options){.path = path}, &db) == BARE_OK);
    assert(bare_db_write(db, NULL, enqueue_jobs, NULL) == BARE_OK);
    worker_state state = {0};
    const bare_job_handler handlers[] = {{"work", run_job}};
    const bare_worker_task ticks[] = {{"bare-test-ticker", 5, count_tick}, {NULL, 86400000, count_tick}};
    bare_workers_options options = {.context = &state, .db = db, .handlers = handlers, .handler_count = 1,
        .job_threads = 2, .poll_ms = 5, .tasks = ticks, .task_count = 2};
    bare_workers *workers;
    assert(bare_workers_start(&(bare_workers_options){.job_threads = 1}, &workers) == BARE_INVALID && !workers);
    assert(bare_workers_start(&(bare_workers_options){0}, &workers) == BARE_INVALID);
    assert(bare_workers_start(&(bare_workers_options){.tasks = &(bare_worker_task){"zero", 0, count_tick},
        .task_count = 1}, &workers) == BARE_INVALID);
    assert(bare_workers_start(&options, &workers) == BARE_OK);
    int64_t settled = 0;
    for (unsigned i = 0; i < 2000 && (settled != 22 || atomic_load(&state.ticks) < 4); ++i) {
        sleep_ms(1);
        assert(bare_db_read(db, NULL, settled_jobs, &settled) == BARE_OK);
    }
    assert(settled == 22 && atomic_load(&state.ran) == 3 && atomic_load(&state.ticks) >= 4);
    uint64_t started = monotonic_ms();
    assert(bare_workers_stop(workers, 2000) == BARE_OK);
    assert(monotonic_ms() - started < 500);

    state = (worker_state){0};
    const bare_worker_task held = {"held", 1, hold_tick};
    options = (bare_workers_options){.context = &state, .tasks = &held, .task_count = 1};
    assert(bare_workers_start(&options, &workers) == BARE_OK);
    while (!atomic_load(&state.ticks)) sleep_ms(1);
    assert(bare_workers_stop(workers, 20) == BARE_DEADLINE);
    assert(bare_workers_stop(workers, 20) == BARE_DEADLINE);
    atomic_store(&state.release, true);
    assert(bare_workers_stop(workers, 2000) == BARE_OK && atomic_load(&state.ticks) == 1);
    assert(bare_db_close(db) == BARE_OK && !unlink(path));
}

int main(void)
{
    cache_driver_cases();
    cache_remember_cases();
    cache_invalidation_case();
    char folder[] = "/tmp/bare-blobs-XXXXXX";
    assert(mkdtemp(folder));
    bare_local_blobs *local;
    assert(bare_local_blobs_open(folder, 8, &local) == BARE_OK);
    bare_blob_driver blobs = bare_local_blobs_interface(local);
    source input = {"blob", 4, 0};
    assert(bare_blob_put(&blobs, NULL, BARE_STR("../out"), 4, stream_read, &input) == BARE_INVALID);
    assert(bare_blob_put(&blobs, NULL, BARE_STR("local"), 9, stream_read, &input) == BARE_TOO_LARGE);
    assert(bare_blob_put(&blobs, NULL, BARE_STR("local"), 4, stream_read, &input) == BARE_OK);
    assert(bare_blob_put(&blobs, NULL, BARE_STR("local"), 8, stream_read, &input) == BARE_BAD_INPUT);
    sink output = {0};
    assert(bare_blob_get(&blobs, NULL, BARE_STR("local"), stream_write, &output) == BARE_OK);
    assert(output.used == 4 && !memcmp(output.data, "blob", 4));
    output = (sink){0};
    assert(bare_blob_get_range(&blobs, NULL, BARE_STR("local"), 1, 2, stream_write, &output) == BARE_OK);
    assert(output.used == 2 && !memcmp(output.data, "lo", 2));
    assert(bare_blob_get_range(&blobs, NULL, BARE_STR("local"), 3, 2, stream_write, &output) == BARE_BAD_INPUT);
    assert(bare_blob_get_range(&blobs, NULL, BARE_STR("local"), 4, 0, stream_write, &output) == BARE_INVALID);
    assert(bare_blob_get_range(&blobs, NULL, BARE_STR("local"), 7, 2, stream_write, &output) == BARE_BAD_INPUT);
    assert(bare_blob_get_range(&blobs, NULL, BARE_STR("absent"), 0, 1, stream_write, &output) == BARE_NOT_FOUND);
    bare_local_blobs_close(local);
    char path[128];
    snprintf(path, sizeof(path), "%s/local", folder);
    assert(!unlink(path) && !rmdir(folder));

    mail_cases();
    worker_cases();
    puts("drivers: cache expiry, bounded loads, concurrent invalidation, atomic and ranged blobs, mail and workers pass");
    return 0;
}
