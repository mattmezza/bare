#include "bare_drivers.h"

#include <assert.h>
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

int main(void)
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
    bare_local_blobs_close(local);
    char path[128];
    snprintf(path, sizeof(path), "%s/local", folder);
    assert(!unlink(path) && !rmdir(folder));

    mail_cases();
    puts("drivers: expiry, byte caps, atomic local publication, mail rendering and replaceable transport pass");
    return 0;
}
