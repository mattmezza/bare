#include "bare_drivers.h"
#include "bare_html.h"
#include "bare_jobs.h"
#include "bare_webhook.h"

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

    message.html = BARE_STR("<b>B</b>");
    bare_mail_inline parts[] = {
        {.content_id = BARE_STR("logo@example.test"), .content_type = BARE_STR("image/png"),
         .data = BARE_STR("\0\xff\n\r\r\n")},
        {.content_id = BARE_STR("another@example.test"), .content_type = BARE_STR("image/gif"),
         .data = BARE_STR("GIF89a")},
    };
    message.inline_parts = parts;
    message.inline_count = 2;
    assert(bare_mail_send(&mail, NULL, &message) == BARE_OK && delivered == 2);

    message.inline_count = 9;
    assert(bare_mail_write(&message, fail_mail_write, &writes) == BARE_TOO_LARGE && writes == 1);
    message.inline_count = 2;

    parts[1].content_id = parts[0].content_id;
    assert(bare_mail_write(&message, fail_mail_write, &writes) == BARE_INVALID && writes == 1);
    parts[1].content_id = BARE_STR("another@example.test");

    parts[0].content_id = BARE_STR("logo@example.test>\r\nX-Extra: yes");
    assert(bare_mail_send(&mail, NULL, &message) == BARE_INVALID && delivered == 2);
    assert(bare_mail_write(&message, fail_mail_write, &writes) == BARE_INVALID && writes == 1);
    parts[0].content_id = BARE_STR("logo@example.test");

    parts[0].content_type = BARE_STR("image/png\r\nX-Extra: yes");
    assert(bare_mail_write(&message, fail_mail_write, &writes) == BARE_INVALID && writes == 1);
    parts[0].content_type = BARE_STR("image/svg+xml");
    assert(bare_mail_write(&message, fail_mail_write, &writes) == BARE_INVALID && writes == 1);
    parts[0].content_type = BARE_STR("image/png");

    message.html = (bare_str){0};
    assert(bare_mail_write(&message, fail_mail_write, &writes) == BARE_INVALID && writes == 1);
    message.html = BARE_STR("<b>B</b>");
    message.inline_parts = NULL;
    assert(bare_mail_write(&message, fail_mail_write, &writes) == BARE_INVALID && writes == 1);
}

/* Asserts the buffer holds exactly the expected markup, then frees it. */
static void expect_html(bare_buffer *buffer, const char *expected)
{
    assert(!buffer->failed && buffer->data && strlen(buffer->data) == buffer->len);
    if (strcmp(buffer->data, expected)) {
        fprintf(stderr, "got %s\nwant %s\n", buffer->data, expected);
        assert(0);
    }
    bare_buffer_free(buffer);
    assert(!buffer->data && !buffer->len && !buffer->capacity && !buffer->failed);
}

static void expect_failed(bare_buffer *buffer)
{
    assert(buffer->failed);
    bare_buffer_free(buffer);
}

static bare_response *builder_page(bare_request *request)
{
    bare_buffer page = {0};
    bare_html_format(&page, "<p>%s</p>", bare_request_header(request, "X-Name").data);
    if (bare_request_header(request, "X-Fail").len) page.failed = true;
    return bare_html_reply(request, 201, &page);
}

static void html_builder_cases(void)
{
    bare_buffer b = {0};
    bare_buffer_printf(&b, "<%s>%d", "raw", 7);
    bare_buffer_append(&b, BARE_STR("&"));
    bare_buffer_append(&b, (bare_str){NULL, 0});
    expect_html(&b, "<raw>7&");
    bare_buffer_append(&b, (bare_str){NULL, 1});
    expect_failed(&b);

    bare_html_format(&b, "<p title=\"%s\">%s</p>", "a&b<c>\"d'e", "<script>");
    expect_html(&b, "<p title=\"a&amp;b&lt;c&gt;&quot;d&#39;e\">&lt;script&gt;</p>");
    const char *volatile missing = NULL; /* Hidden from GCC's null %s warning. */
    bare_html_format(&b, "[%.*s|%.3s|%5s|%-5s|%c%c|%s|%%]", 4, "\"'<>rest", "a&bcd", "ab", "<", '<', 'x', missing);
    expect_html(&b, "[&quot;&#39;&lt;&gt;|a&amp;b|   ab|&lt;    |&lt;x||%]");
    bare_html_format(&b, "%*s|%-*s|%.*s", 4, "x", 3, "y", -1, "all");
    expect_html(&b, "   x|y  |all");
    bare_html_format(&b, "%d %i %u %ld %lu %lld %llu %zu %zd %x %X %o %#x %hhd %hu", -1, 2, 3u, -4L, 5UL, -6LL, 7ULL,
                     (size_t)8, (size_t)9, 255u, 255u, 8u, 255u, 300, 70000);
    expect_html(&b, "-1 2 3 -4 5 -6 7 8 9 ff FF 10 0xff 44 4464");
    bare_html_format(&b, "%5d|%-5d|%05d|%+d|%.3d|%*d|%f|%.2f|%8.3f|%g|%e|%Lg", 42, 42, 42, 42, 7, -4, 9,
                     1.5, 3.14159, 2.5, 0.0001, 12345.0, (long double)0.5);
    expect_html(&b, "   42|42   |00042|+42|007|9   |1.500000|3.14|   2.500|0.0001|1.234500e+04|0.5");
    bare_html_format(&b, "plain");
    expect_html(&b, "plain");

    /* Unsupported or malformed conversions fail instead of guessing. The
     * format is built at run time so the compiler does not reject it. */
    const char *unsupported[] = {"%n", "%p", "%ls", "%m", "trailing %", "%'d", "%q"};
    for (size_t i = 0; i < sizeof(unsupported) / sizeof(*unsupported); ++i) {
        int sink_value = 0;
        bare_html_format(&b, unsupported[i], &sink_value);
        assert(!sink_value);
        expect_failed(&b);
    }
    const char *no_format = NULL;
    bare_html_format(&b, no_format, 0);
    expect_failed(&b);

    bare_html_text(&b, "<&>\"'");
    bare_html_text(&b, NULL);
    bare_html_text_str(&b, (bare_str){"a\0b", 3});
    expect_html(&b, "&lt;&amp;&gt;&quot;&#39;a&#xfffd;b");
    bare_html_text_str(&b, (bare_str){NULL, 2});
    expect_failed(&b);
    bare_html_raw(&b, BARE_STR("<b>trusted</b>"));
    expect_html(&b, "<b>trusted</b>");

    bare_html_attr(&b, "title", "\"><script>");
    bare_html_attr(&b, "aria-label", NULL);
    bare_html_attr(&b, "data-id", "7");
    bare_html_attr(&b, "xlink:href", "javascript:alert(1)");
    bare_html_attr(&b, "href", "/a?b=1&c=2");
    bare_html_attr(&b, "hx-get", "/items");
    bare_html_attr(&b, "data-online", "yes");
    expect_html(&b, " title=\"&quot;&gt;&lt;script&gt;\" data-id=\"7\" xlink:href=\"about:invalid\""
                    " href=\"/a?b=1&amp;c=2\" hx-get=\"/items\" data-online=\"yes\"");
    const char *rejected[] = {"onclick", "onload", "style", "srcdoc", "srcset", "hx-on:click", "hx-on::load",
        "data-hx-on:click", "hx-vals", "data-hx-vals", "hx-headers", "hx-vars", "hx-trigger", "x-on:click",
        "x-data", "Title", "", "1x", "-x", "a b", "a\"", "a=b", "@click", ":class",
        "a2345678901234567890123456789012345678901234567890123456789012345"};
    for (size_t i = 0; i < sizeof(rejected) / sizeof(*rejected); ++i) {
        bare_html_attr(&b, rejected[i], "x");
        expect_failed(&b);
    }
    bare_html_attr(&b, NULL, "x");
    expect_failed(&b);

    const struct { const char *url; bool safe; } urls[] = {
        {"https://example.com/a", true}, {"HTTP://example.com", true}, {"MailTo:ada@example.com", true},
        {"/path", true}, {"./x", true}, {"../x", true}, {"?q=1", true}, {"#frag", true}, {"", true},
        {"page.html", true}, {"a/b:c", true}, {"?x=javascript:1", true}, {"#javascript:x", true},
        {"//evil.example", true}, {"javascript&#58;alert(1)", true},
        {"javascript:alert(1)", false}, {"JaVaScRiPt:alert(1)", false}, {" \t\njavascript:x", false},
        {"\x01javascript:x", false}, {"java\tscript:x", false}, {"java\nscript:x", false},
        {"java\rscript:x", false}, {"data:text/html,<b>", false}, {"vbscript:x", false},
        {"file:///etc/passwd", false}, {"ftp://example.com", false}, {"httpsx:x", false},
        {"a b:c", false}, {":x", false},
    };
    for (size_t i = 0; i < sizeof(urls) / sizeof(*urls); ++i) {
        bool safe = bare_html_url(&b, urls[i].url);
        if (safe != urls[i].safe) fprintf(stderr, "url %zu: %s\n", i, urls[i].url);
        assert(safe == urls[i].safe);
        assert(!b.failed && (safe || !strcmp(b.data, "about:invalid")));
        bare_buffer_free(&b);
    }
    assert(bare_html_url(&b, "/q?a=1&b=\"2\"") && !strcmp(b.data, "/q?a=1&amp;b=&quot;2&quot;"));
    bare_buffer_free(&b);
    assert(bare_html_url(&b, "javascript&#58;x") && !strcmp(b.data, "javascript&amp;#58;x"));
    bare_buffer_free(&b);
    assert(!bare_html_url(&b, NULL) && !b.data);

    /* Growth across many writes, then a sticky ceiling. */
    for (int i = 0; i < 10000; ++i) bare_html_format(&b, "<li>%d %s</li>", i, "&");
    assert(!b.failed && b.len == strlen(b.data) && strstr(b.data, "<li>9999 &amp;</li>"));
    bare_buffer_free(&b);
    char *block = malloc(1024 * 1024);
    assert(block);
    memset(block, 'a', 1024 * 1024);
    for (int i = 0; i < 16; ++i) bare_buffer_append(&b, (bare_str){block, 1024 * 1024});
    assert(!b.failed && b.len == BARE_BUFFER_MAX && b.data[b.len] == '\0');
    bare_html_text(&b, "x");
    assert(b.failed && b.len == BARE_BUFFER_MAX && b.data[b.len] == '\0');
    bare_buffer_append(&b, BARE_STR("y"));
    bare_html_format(&b, "%d", 1);
    assert(b.failed && b.len == BARE_BUFFER_MAX);
    bare_buffer_free(&b);
    bare_html_format(&b, "%*d", 1 << 30, 1);
    expect_failed(&b);
    bare_html_format(&b, "%*s", 1 << 30, "x");
    expect_failed(&b);
    free(block);

    const bare_route routes[] = {{.method = BARE_GET, .path = "/page", .access = BARE_PUBLIC,
        .handler = builder_page}};
    const bare_app app = {.routes = routes, .route_count = 1};
    const bare_header name = {"X-Name", "<Ada>"}, failing[] = {{"X-Name", "x"}, {"X-Fail", "1"}};
    bare_test_response response;
    assert(bare_test_request(&app, &(bare_test_input){.method = BARE_GET, .target = "/page", .headers = &name,
        .header_count = 1}, &response) == BARE_OK);
    assert(response.code == 201 && !strcmp(response.body.data, "<p>&lt;Ada&gt;</p>"));
    bare_test_response_destroy(&response);
    assert(bare_test_request(&app, &(bare_test_input){.method = BARE_GET, .target = "/page", .headers = failing,
        .header_count = 2}, &response) == BARE_OK);
    assert(response.code == 500);
    bare_test_response_destroy(&response);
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

static bool has_header(const bare_webhook_headers *headers, const char *name, const char *value)
{
    for (size_t i = 0; i < headers->count; ++i)
        if (!strcmp(headers->items[i].name, name)) return !strcmp(headers->items[i].value, value);
    return false;
}

static void webhook_signer_cases(void)
{
    static const char slack_body[] = "token=xyzz0WbapA4vBCDEFasx0q6G&team_id=T1DC2JH3J&team_domain=testteamnow"
        "&channel_id=G8PSS9T3V&channel_name=foobar&user_id=U2CERLKJA&user_name=roadrunner"
        "&command=%2Fwebhook-collect&text=&response_url=https%3A%2F%2Fhooks.slack.com%2Fcommands%2FT1DC2JH3J"
        "%2F397700885554%2F96rGlfmibIGlgcZRskXaIFfN&trigger_id=398738663015.47445629121.803a0bc887a14d10d2c447fce8b6703c";
    bare_webhook_headers headers;
    const bare_webhook_signer slack = {.sign = bare_webhook_sign_slack};
    assert(bare_webhook_sign(&slack, &(bare_webhook_message){.body = {slack_body, sizeof(slack_body) - 1},
        .secret = BARE_STR("8f742231b10e8888abcd99yyyzzz85a5"), .timestamp = 1531420618}, &headers) == BARE_OK);
    assert(headers.count == 2 && !strcmp(headers.items[0].name, "X-Slack-Signature") &&
           has_header(&headers, "X-Slack-Signature", "v0=a2114d57b48eac39b9ad189dd8316235a7b4a8d21a10bd27519666489c69b503") &&
           has_header(&headers, "X-Slack-Request-Timestamp", "1531420618"));
    const bare_webhook_hmac chat = {"X-Chat-Signature", "X-Chat-Delivery"};
    const bare_webhook_signer hmac = {&chat, bare_webhook_sign_hmac};
    const bare_webhook_message hi = {.id = BARE_STR("42"), .body = BARE_STR("{\"text\":\"hi\"}"),
        .secret = BARE_STR("chat-secret"), .timestamp = 1};
    assert(bare_webhook_sign(&hmac, &hi, &headers) == BARE_OK && headers.count == 2 &&
           has_header(&headers, "X-Chat-Signature", "sha256=3eed80198bb2bc7e85cd1f898ed91aa64bc5907684be4a91332d4097a86629fc") &&
           has_header(&headers, "X-Chat-Delivery", "42"));
    assert(bare_webhook_sign(&hmac, &(bare_webhook_message){.body = hi.body, .secret = hi.secret}, &headers) ==
           BARE_INVALID && !headers.count);
    const bare_webhook_signer bare = {.sign = bare_webhook_sign_bare};
    assert(bare_webhook_sign(&bare, &(bare_webhook_message){.id = BARE_STR("delivery-1"),
        .topic = BARE_STR("issue.created"), .body = BARE_STR("{\"id\":1}"),
        .secret = BARE_STR("local-webhook-fixture-only-0123456789"), .timestamp = 1700000000}, &headers) == BARE_OK);
    assert(headers.count == 4 && has_header(&headers, "Bare-Delivery-Id", "delivery-1") &&
           has_header(&headers, "Bare-Topic", "issue.created") && has_header(&headers, "Bare-Timestamp", "1700000000") &&
           has_header(&headers, "Bare-Signature", "v1=547ce1c9c63ccca3892052d36bf1e86bd1a13217ceeb0bcf85aa879f427f8def"));
    assert(bare_webhook_sign(&bare, &(bare_webhook_message){.id = BARE_STR("a\r\nb"), .topic = BARE_STR("t"),
        .secret = BARE_STR("k"), .timestamp = 1}, &headers) == BARE_INVALID);
    assert(bare_webhook_sign(&slack, &(bare_webhook_message){.timestamp = 1}, &headers) == BARE_INVALID);
    assert(bare_webhook_header_add(&headers, "X-Bad", BARE_STR("a\nb")) == BARE_INVALID);
    assert(bare_webhook_signature_equal(BARE_STR("v0=abc"), BARE_STR("v0=abc")) &&
           !bare_webhook_signature_equal(BARE_STR("v0=abc"), BARE_STR("v0=abd")) &&
           !bare_webhook_signature_equal(BARE_STR("v0=abc"), BARE_STR("v0=ab")));
    bare_webhook_transport transport;
    assert(bare_webhook_public_transport(&(bare_webhook_fetch_options){.timeout_ms = 60001}, &transport) ==
           BARE_INVALID && !transport.post);
    assert(bare_webhook_public_transport(NULL, &transport) == BARE_OK && transport.post);
}

typedef struct {
    char url[64], secret[64];
    bare_status resolved, sent;
    int reply, posts;
    char subscription[65], headers[1024], body[BARE_WEBHOOK_MAX_BODY + 1];
} hook_fixture;

static bare_status hook_resolve(void *context, bare_tx *tx, bare_str subscription, bare_webhook_target *target)
{
    (void)tx;
    hook_fixture *fixture = context;
    snprintf(fixture->subscription, sizeof(fixture->subscription), "%.*s", (int)subscription.len, subscription.data);
    snprintf(target->url, sizeof(target->url), "%s", fixture->url);
    snprintf(target->secret, sizeof(target->secret), "%s", fixture->secret);
    target->signer = (bare_webhook_signer){.sign = bare_webhook_sign_slack};
    return fixture->resolved;
}

static bare_status hook_post(void *context, const bare_webhook_post *post, int *http_status)
{
    hook_fixture *fixture = context;
    fixture->posts++;
    size_t used = 0;
    for (size_t i = 0; i < post->header_count; ++i)
        used += (size_t)snprintf(fixture->headers + used, sizeof(fixture->headers) - used, "%s: %s\n",
                                 post->headers[i].name, post->headers[i].value);
    assert(!strcmp(post->url, fixture->url) && post->body.len < sizeof(fixture->body));
    memcpy(fixture->body, post->body.data, post->body.len);
    fixture->body[post->body.len] = 0;
    *http_status = fixture->sent == BARE_OK ? fixture->reply : 0;
    return fixture->sent;
}

typedef struct { const bare_webhook_event *event; } hook_enqueue;

static bare_status hook_enqueue_tx(bare_tx *tx, void *context)
{
    return bare_webhook_enqueue(tx, ((hook_enqueue *)context)->event);
}

static bare_status hook_sql_tx(bare_tx *tx, void *context)
{
    return bare_tx_exec(tx, context, NULL, 0, NULL);
}

typedef struct { char id[65], status[16], kind[32], payload[80]; int64_t attempts, last, delivered_at, size; } hook_row;

static bare_status hook_row_read(const bare_row *row, void *context)
{
    hook_row *out = context;
    bare_str id = bare_row_get(row, 0).bytes, status = bare_row_get(row, 1).bytes;
    snprintf(out->id, sizeof(out->id), "%.*s", (int)id.len, id.data);
    snprintf(out->status, sizeof(out->status), "%.*s", (int)status.len, status.data);
    out->attempts = bare_row_get(row, 2).i64;
    out->last = bare_row_get(row, 3).i64;
    out->delivered_at = bare_row_get(row, 4).i64;
    out->size = bare_row_get(row, 5).i64;
    bare_str kind = bare_row_get(row, 6).bytes, payload = bare_row_get(row, 7).bytes;
    snprintf(out->kind, sizeof(out->kind), "%.*s", (int)kind.len, kind.data);
    snprintf(out->payload, sizeof(out->payload), "%.*s", (int)payload.len, payload.data);
    return BARE_OK;
}

static bare_status hook_row_tx(bare_tx *tx, void *context)
{
    return bare_tx_query(tx, "SELECT d.id,d.status,d.attempts,d.last_status,coalesce(d.delivered_at,0),"
        " length(d.body),j.kind,j.payload FROM bare_webhook_deliveries d JOIN bare_jobs j ON j.payload=d.id"
        " ORDER BY j.id DESC LIMIT 1", NULL, 0, hook_row_read, context);
}

static hook_row hook_latest(bare_db *db)
{
    hook_row row = {0};
    assert(bare_db_read(db, NULL, hook_row_tx, &row) == BARE_OK);
    return row;
}

static bare_status hook_enqueue_event(bare_db *db, const bare_webhook_event *event)
{
    return bare_db_write(db, NULL, hook_enqueue_tx, &(hook_enqueue){event});
}

static void webhook_outbox_cases(void)
{
    char path[] = "/tmp/bare-outbox-XXXXXX";
    int file = mkstemp(path);
    assert(file >= 0);
    close(file);
    FILE *source = fopen("starters/team/migrations/0019_webhook_deliveries.sql", "rb");
    assert(source);
    static char schema[4096];
    schema[fread(schema, 1, sizeof(schema) - 1, source)] = 0;
    fclose(source);
    const bare_migration migrations[] = {{.id = "0001_jobs", .sql = "CREATE TABLE bare_jobs (id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " kind TEXT NOT NULL, payload TEXT NOT NULL, locale TEXT NOT NULL, available_at INTEGER NOT NULL,"
        " max_attempts INTEGER NOT NULL, attempts INTEGER NOT NULL DEFAULT 0,"
        " lease_until INTEGER NOT NULL DEFAULT 0, state TEXT NOT NULL DEFAULT 'pending') STRICT"},
        {.id = "0019_webhook_deliveries", .sql = schema}};
    bare_db *db;
    assert(bare_db_open(&(bare_db_options){.path = path}, &db) == BARE_OK);
    assert(bare_db_migrate(db, migrations, 2, BARE_MIGRATE_APPLY, NULL, NULL) == BARE_OK);

    static char large[BARE_WEBHOOK_MAX_BODY + 2];
    memset(large, 'a', sizeof(large));
    memcpy(large, "{\"text\":\"", 9);
    memcpy(large + 60000 - 2, "\"}", 2);
    bare_webhook_event event = {.topic = BARE_STR("message.created"), .json = {large, 60000},
        .subscription = BARE_STR("integration:42"), .reference = BARE_STR("message:7"), .max_attempts = 3};
    bare_webhook_event bad = event;
    bad.subscription = BARE_STR("integration 42");
    assert(hook_enqueue_event(db, &bad) == BARE_INVALID);
    bad = event;
    bad.subscription = (bare_str){0};
    assert(hook_enqueue_event(db, &bad) == BARE_INVALID);
    bad.reference = (bare_str){0};
    assert(hook_enqueue_event(db, &bad) == BARE_INVALID);
    bad = event;
    memcpy(large + BARE_WEBHOOK_MAX_BODY - 1, "\"}", 2);
    bad.json = (bare_str){large, BARE_WEBHOOK_MAX_BODY + 1};
    assert(hook_enqueue_event(db, &bad) == BARE_INVALID);
    bad.json = BARE_STR("[1]");
    assert(hook_enqueue_event(db, &bad) == BARE_BAD_INPUT);
    assert(hook_enqueue_event(db, &event) == BARE_OK);
    hook_row row = hook_latest(db);
    assert(!strcmp(row.status, "pending") && !row.attempts && row.size == 60000 &&
           !strcmp(row.kind, BARE_WEBHOOK_DELIVERY_JOB) && strlen(row.payload) == 64 && !strcmp(row.payload, row.id));

    hook_fixture *fixture = calloc(1, sizeof(*fixture));
    assert(fixture);
    snprintf(fixture->url, sizeof(fixture->url), "https://hooks.example.test/42");
    snprintf(fixture->secret, sizeof(fixture->secret), "rotated-after-enqueue");
    fixture->sent = BARE_OK;
    fixture->reply = 503;
    const bare_webhook_outbox outbox = {.db = db, .context = fixture, .resolve = hook_resolve,
        .transport = {.context = fixture, .post = hook_post}};
    assert(bare_db_write(db, NULL, hook_sql_tx, "UPDATE bare_webhook_deliveries SET body='{\"text\":\"edited\"}'"
        " WHERE reference='message:7' AND status='pending'") == BARE_OK);
    bare_job job;
    assert(bare_job_claim(db, 100, 30, &job) == BARE_OK);
    assert(bare_webhook_deliver(&outbox, &job, 100) == BARE_IO && fixture->posts == 1);
    row = hook_latest(db);
    assert(!strcmp(row.status, "pending") && row.attempts == 1 && row.last == 503);
    assert(bare_job_fail(db, 100, &job) == BARE_OK);
    fixture->reply = 204;
    assert(bare_job_claim(db, 200, 30, &job) == BARE_OK);
    assert(bare_webhook_deliver(&outbox, &job, 200) == BARE_OK && fixture->posts == 2);
    assert(!strcmp(fixture->subscription, "integration:42") && !strcmp(fixture->body, "{\"text\":\"edited\"}"));
    bare_webhook_headers expected;
    assert(bare_webhook_sign(&(bare_webhook_signer){.sign = bare_webhook_sign_slack}, &(bare_webhook_message){
        .body = BARE_STR("{\"text\":\"edited\"}"), .secret = BARE_STR("rotated-after-enqueue"), .timestamp = 200},
        &expected) == BARE_OK);
    char line[160];
    snprintf(line, sizeof(line), "Content-Type: application/json\nX-Slack-Signature: %s\nX-Slack-Request-Timestamp: 200\n",
             expected.items[0].value);
    assert(!strcmp(fixture->headers, line));
    row = hook_latest(db);
    assert(!strcmp(row.status, "delivered") && row.attempts == 2 && row.last == 204 && row.delivered_at == 200);
    assert(bare_job_ack(db, 200, &job) == BARE_OK);
    assert(bare_webhook_deliver(&outbox, &job, 201) == BARE_OK && fixture->posts == 2);

    event.json = BARE_STR("{\"text\":\"second\"}");
    event.max_attempts = 1;
    assert(hook_enqueue_event(db, &event) == BARE_OK);
    fixture->sent = BARE_IO;
    assert(bare_job_claim(db, 300, 30, &job) == BARE_OK);
    assert(bare_webhook_deliver(&outbox, &job, 300) == BARE_IO && fixture->posts == 3);
    row = hook_latest(db);
    assert(!strcmp(row.status, "failed") && row.attempts == 1 && row.last == 0);
    assert(bare_job_fail(db, 300, &job) == BARE_OK);

    assert(hook_enqueue_event(db, &event) == BARE_OK);
    fixture->resolved = BARE_NOT_FOUND;
    assert(bare_job_claim(db, 400, 30, &job) == BARE_OK);
    assert(bare_webhook_deliver(&outbox, &job, 400) == BARE_OK && fixture->posts == 3);
    row = hook_latest(db);
    assert(!strcmp(row.status, "failed"));
    assert(bare_job_ack(db, 400, &job) == BARE_OK);

    assert(hook_enqueue_event(db, &event) == BARE_OK);
    assert(bare_db_write(db, NULL, hook_sql_tx, "DELETE FROM bare_webhook_deliveries WHERE status='pending'") == BARE_OK);
    assert(bare_job_claim(db, 500, 30, &job) == BARE_OK);
    assert(bare_webhook_deliver(&outbox, &job, 500) == BARE_OK && fixture->posts == 3);
    assert(bare_job_ack(db, 500, &job) == BARE_OK);

    assert(hook_enqueue_event(db, &(bare_webhook_event){.topic = BARE_STR("issue.created"),
        .json = BARE_STR("{\"id\":1}"), .max_attempts = 1}) == BARE_OK);
    assert(bare_job_claim(db, 600, 30, &job) == BARE_OK && !strcmp(job.kind, BARE_WEBHOOK_JOB));
    assert(bare_webhook_deliver(&outbox, &job, 600) == BARE_INVALID);
    free(fixture);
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
    html_builder_cases();
    worker_cases();
    webhook_signer_cases();
    webhook_outbox_cases();
    puts("drivers: cache expiry, bounded loads, concurrent invalidation, atomic and ranged blobs, mail, HTML builder, workers and webhooks pass");
    return 0;
}
