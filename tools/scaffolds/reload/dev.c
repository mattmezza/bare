#include "dev.h"
#include "embedded.h"

#include <dirent.h>
#include <fcntl.h>
#include <openssl/crypto.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    char generation[25];
    bool loaded;
    bare_templates templates;
} dev_request;

static bare_str read_file(bare_request *request, int directory, const char *path, size_t limit)
{
    int fd = openat(directory, path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return (bare_str){0};
    struct stat stat;
    bare_str result = {0};
    if (!fstat(fd, &stat) && S_ISREG(stat.st_mode) && stat.st_size >= 0 &&
        (uint64_t)stat.st_size <= limit) {
        size_t length = (size_t)stat.st_size;
        char *bytes = bare_request_alloc(request, length + 1);
        size_t total = 0;
        while (bytes && total < length) {
            ssize_t n = read(fd, bytes + total, length - total);
            if (n <= 0) break;
            total += (size_t)n;
        }
        if (bytes && total == length) result = (bare_str){bytes, total};
    }
    close(fd);
    return result;
}

bare_status app_dev_prepare(bare_request *request)
{
    const app_dev_settings settings = app_dev_config(request);
    if (!settings.directory) return BARE_OK;
    dev_request *dev = bare_request_alloc(request, sizeof(*dev));
    if (!dev) return BARE_INTERNAL;
    int dir = open(settings.directory, O_DIRECTORY | O_RDONLY | O_CLOEXEC);
    if (dir >= 0) {
        bare_str value = read_file(request, dir, "CURRENT", 24);
        close(dir);
        if (value.len == 24 && strspn(value.data, "0123456789abcdef") == value.len)
            memcpy(dev->generation, value.data, value.len);
    }
    bare_request_set_local(request, dev);
    return BARE_OK;
}

static int snapshot(bare_request *request, const dev_request *dev)
{
    const app_dev_settings settings = app_dev_config(request);
    if (!dev || !dev->generation[0] || !settings.directory) return -1;
    int root = open(settings.directory, O_DIRECTORY | O_RDONLY | O_CLOEXEC);
    if (root < 0) return -1;
    int generation = openat(root, dev->generation, O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    close(root);
    return generation;
}

const bare_templates *app_dev_templates(bare_request *request)
{
    dev_request *dev = bare_request_local(request);
    if (!dev) return &app_templates;
    if (dev->loaded) return &dev->templates;
    int assets = snapshot(request, dev);
    if (assets < 0) return &app_templates;
    DIR *dir = fdopendir(assets);
    if (!dir) {
        close(assets);
        return &app_templates;
    }
    bare_template *entries = bare_request_alloc(request, 128 * sizeof(*entries));
    if (!entries) {
        closedir(dir);
        return &app_templates;
    }
    size_t count = 0;
    struct dirent *entry;
    while (count < 128 && (entry = readdir(dir))) {
        size_t len = strlen(entry->d_name);
        if (len < 6 || len > 64 || strcmp(entry->d_name + len - 5, ".html") ||
            strspn(entry->d_name, "abcdefghijklmnopqrstuvwxyz0123456789_") != len - 5) continue;
        bare_str content = read_file(request, assets, entry->d_name, 65536);
        char *name = bare_request_alloc(request, len - 4);
        if (!content.data || !name) break;
        memcpy(name, entry->d_name, len - 5);
        entries[count++] = (bare_template){name, content};
    }
    closedir(dir);
    dev->loaded = true;
    dev->templates = (bare_templates){entries, count};
    return &dev->templates;
}

bare_str app_dev_css(bare_request *request)
{
    int assets = snapshot(request, bare_request_local(request));
    if (assets < 0) return app_css;
    bare_str css = read_file(request, assets, "app.css", 1024 * 1024);
    close(assets);
    return css.data ? css : app_css;
}

bare_str app_dev_injection(bare_request *request)
{
    const dev_request *dev = bare_request_local(request);
    if (!dev || !dev->generation[0]) return (bare_str){0};
    char *html = bare_request_alloc(request, 128);
    if (!html) return (bare_str){0};
    int length = snprintf(html, 128, "<script src=\"/__bare/reload.js?%s\" defer></script>", dev->generation);
    return length > 0 && length < 128 ? (bare_str){html, (size_t)length} : (bare_str){0};
}

bare_status app_dev_cookie(bare_request *request, bare_response *response)
{
    const app_dev_settings settings = app_dev_config(request);
    if (!settings.secret || !bare_request_local(request)) return BARE_OK;
    return bare_response_cookie(response, "bare_reload", settings.secret, 86400, false);
}

typedef struct {
    const char *generation;
    unsigned round;
} generation_stream;

static bare_stream_result send_generation(void *context, bare_stream_buffer *buffer)
{
    generation_stream *stream = context;
    if (stream->round == 0) {
        ++stream->round;
        int length = snprintf(buffer->data, buffer->capacity, "retry: 500\nid: %s\ndata: %s\n\n",
                              stream->generation, stream->generation);
        if (length <= 0 || (size_t)length >= buffer->capacity) return BARE_STREAM_END;
        buffer->len = (size_t)length;
        return BARE_STREAM_CHUNK;
    }
    return BARE_STREAM_END;
}

bare_response *app_dev_events(bare_request *request)
{
    const app_dev_settings settings = app_dev_config(request);
    bare_str cookie = bare_request_cookie(request, "bare_reload");
    bare_str site = bare_request_header(request, "Sec-Fetch-Site");
    dev_request *dev = bare_request_local(request);
    if (!settings.secret || !cookie.data || cookie.len != 64 ||
        CRYPTO_memcmp(cookie.data, settings.secret, 64) || !dev || !dev->generation[0] ||
        site.len != sizeof("same-origin") - 1 || memcmp(site.data, "same-origin", site.len))
        return bare_error(request, BARE_FORBIDDEN);
    generation_stream *stream = bare_request_alloc(request, sizeof(*stream));
    if (!stream) return bare_error(request, BARE_INTERNAL);
    stream->generation = dev->generation;
    return bare_stream(request, "text/event-stream", 600, send_generation, NULL, stream);
}

bare_response *app_dev_script(bare_request *request)
{
    bare_str generation = bare_request_query(request);
    if (!bare_request_local(request) || generation.len != 24 ||
        strspn(generation.data, "0123456789abcdef") != 24)
        return bare_error(request, BARE_NOT_FOUND);
    char script[768];
    int size = snprintf(script, sizeof(script),
        "(() => {const current='%s';const events=new EventSource('/__bare/events');"
        "events.onmessage=(event)=>{if(event.data!==current){events.close();location.reload();}};})();\n",
        generation.data);
    if (size <= 0 || (size_t)size >= sizeof(script)) return bare_error(request, BARE_INTERNAL);
    return bare_reply(request, 200, "text/javascript", (bare_str){script, (size_t)size});
}
