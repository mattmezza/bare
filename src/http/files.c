#include "internal.h"
#include "files.h"
#include "io/spool.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

size_t bare_upload_size(const bare_request *request)
{
    return request && request->spool ? request->upload_size : request ? request->body.len : 0;
}

bare_status bare_upload_read(const bare_request *request, size_t offset, char *out,
                             size_t capacity, size_t *count)
{
    if (!count) return BARE_INVALID;
    *count = 0;
    if (!request || (capacity && !out)) return BARE_INVALID;
    if (bare_request_cancelled(request)) return BARE_CANCELLED;
    if (request->spool) return bare_spool_read(request->spool, offset, out, capacity, count);
    if (offset >= request->body.len || !capacity) return BARE_OK;
    size_t size = request->body.len - offset;
    if (size > capacity) size = capacity;
    memcpy(out, request->body.data + offset, size);
    *count = size;
    return BARE_OK;
}

typedef struct { bare_request *request; size_t offset; } upload_source;

static bare_status read_upload(void *context, char *out, size_t capacity, size_t *count)
{
    upload_source *upload = context;
    bare_status status = bare_upload_read(upload->request, upload->offset, out, capacity, count);
    if (status == BARE_OK) upload->offset += *count;
    return status;
}

bare_status bare_upload_to_blob(bare_request *request, const bare_blob_driver *driver, bare_str key)
{
    upload_source source = {request, 0};
    return bare_blob_put(driver, request, key, bare_upload_size(request), read_upload, &source);
}

static void close_body(void *context)
{
    struct bare_file_body *file = context;
    if (file->fd >= 0) close(file->fd);
}

static bool equal(bare_str value, const char *text)
{
    return value.data && text && value.len == strlen(text) && !memcmp(value.data, text, value.len);
}

static bool number(const char **text, size_t *value)
{
    if (**text < '0' || **text > '9') return false;
    *value = 0;
    do {
        unsigned digit = (unsigned)(**text - '0');
        if (*value > (SIZE_MAX - digit) / 10) return false;
        *value = *value * 10 + digit;
        ++*text;
    } while (**text >= '0' && **text <= '9');
    return true;
}

static bool range(bare_str requested, size_t size, size_t *offset, size_t *length)
{
    if (requested.len < 7 || requested.len > 128 || strncmp(requested.data, "bytes=", 6) || !size)
        return false;
    const char *input = requested.data + 6;
    size_t start, last;
    if (*input == '-') {
        ++input;
        if (!number(&input, &last) || *input || !last) return false;
        *length = last > size ? size : last;
        *offset = size - *length;
        return true;
    }
    if (!number(&input, &start) || *input != '-' || start >= size) return false;
    ++input;
    last = size - 1;
    if (*input && (!number(&input, &last) || *input || last < start)) return false;
    if (last >= size) last = size - 1;
    *offset = start;
    *length = last - start + 1;
    return true;
}

static bare_status disposition(bare_response *response, const char *name)
{
    if (!name) return BARE_OK;
    if (!*name || strlen(name) > 180 || strpbrk(name, "/\\\r\n")) return BARE_BAD_INPUT;
    char encoded[590] = "attachment; filename*=UTF-8''";
    size_t used = strlen(encoded);
    static const char hex[] = "0123456789ABCDEF";
    for (const unsigned char *cursor = (const unsigned char *)name; *cursor; ++cursor) {
        unsigned char c = *cursor;
        if (c < 32 || c == 127) return BARE_BAD_INPUT;
        if (strchr("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz-_.", c))
            encoded[used++] = (char)c;
        else {
            encoded[used++] = '%';
            encoded[used++] = hex[c >> 4];
            encoded[used++] = hex[c & 15];
        }
    }
    encoded[used] = 0;
    return bare_response_header(response, "Content-Disposition", encoded);
}

static bool none_match(bare_str header, const char *tag);

/* Choose 200, 206, 304 or 416 for a representation of size bytes and add the
 * shared headers. A 206 sends at most window bytes from the requested start.
 * On 200 and 206, offset and length name the bytes to send. */
static bare_response *plan_reply(bare_request *request, size_t size, size_t window, bool ranges,
                                 const bare_file_options *options, size_t *offset, size_t *length)
{
    const char *etag = options ? options->etag : NULL;
    if (etag && (!bare_valid_header("ETag", etag) || strlen(etag) < 2 ||
        strlen(etag) > 256 || *etag != '"' || etag[strlen(etag) - 1] != '"'))
        return bare_error(request, BARE_INVALID);
    const char *type = options && options->content_type ? options->content_type : "application/octet-stream";
    bare_str match = bare_request_header(request, "If-None-Match");
    bare_str requested = ranges ? bare_request_header(request, "Range") : (bare_str){0};
    bare_str if_range = bare_request_header(request, "If-Range");
    int code = 200;
    char content_range[96] = {0};
    *offset = 0;
    *length = size;
    if (etag ? none_match(match, etag) : equal(match, "*")) code = 304;
    else if (requested.data && (!if_range.data || equal(if_range, etag))) {
        if (range(requested, size, offset, length)) {
            code = 206;
            if (*length > window) *length = window;
            snprintf(content_range, sizeof(content_range), "bytes %zu-%zu/%zu", *offset,
                     *offset + *length - 1, size);
        } else {
            code = 416;
            snprintf(content_range, sizeof(content_range), "bytes */%zu", size);
        }
    }
    bare_response *response = bare_reply(request, code, type, BARE_STR(""));
    if (!response || (ranges && bare_response_header(response, "Accept-Ranges", "bytes") != BARE_OK) ||
        (etag && bare_response_header(response, "ETag", etag) != BARE_OK) ||
        (*content_range && bare_response_header(response, "Content-Range", content_range) != BARE_OK))
        return bare_error(request, BARE_INTERNAL);
    bare_status status = disposition(response, options ? options->attachment : NULL);
    response->private_revalidate = etag && options->private_revalidate && code != 416;
    return status == BARE_OK ? response : bare_error(request, status);
}

static struct bare_file_body *file_body(bare_request *request, int fd)
{
    struct bare_file_body *file = bare_request_alloc(request, sizeof(*file));
    if (!file || !bare_on_cleanup(request, close_body, file)) return NULL;
    *file = (struct bare_file_body){.fd = fd};
    return file;
}

static bool sending(const bare_response *response)
{
    return response->code == 200 || response->code == 206;
}

bare_response *bare_file_reply(bare_request *request, int fd, const bare_file_options *options)
{
    struct stat metadata;
    if (fd < 0 || fstat(fd, &metadata) || !S_ISREG(metadata.st_mode) || metadata.st_size < 0 ||
        (uintmax_t)metadata.st_size > SIZE_MAX) {
        if (fd >= 0) close(fd);
        return bare_error(request, BARE_IO);
    }
    struct bare_file_body *file = file_body(request, fd);
    if (!file) {
        close(fd);
        return bare_error(request, BARE_INTERNAL);
    }
    bare_response *response = plan_reply(request, (size_t)metadata.st_size, SIZE_MAX, true, options,
                                         &file->offset, &file->length);
    if (response && sending(response)) response->file = file;
    return response;
}

/* Accept-Encoding allows gzip unless q=0 or only an unlisted "*" is refused. */
static bool accepts_gzip(bare_str header)
{
    bool gzip = false, listed = false, any = false;
    const char *cursor = header.data, *limit = header.data ? header.data + header.len : NULL;
    while (cursor && cursor < limit) {
        const char *end = memchr(cursor, ',', (size_t)(limit - cursor));
        if (!end) end = limit;
        while (cursor < end && (*cursor == ' ' || *cursor == '\t')) ++cursor;
        const char *name = cursor;
        while (cursor < end && *cursor != ';' && *cursor != ' ' && *cursor != '\t') ++cursor;
        size_t length = (size_t)(cursor - name);
        bool refused = false;
        for (const char *q = memchr(cursor, ';', (size_t)(end - cursor)); q; ) {
            ++q;
            while (q < end && (*q == ' ' || *q == '\t')) ++q;
            if (end - q >= 2 && (*q == 'q' || *q == 'Q') && q[1] == '=') {
                const char *value = q + 2, *stop = value;
                while (stop < end && *stop != ';' && *stop != ' ' && *stop != '\t') ++stop;
                refused = stop > value && *value == '0';
                for (const char *digit = value + 1; refused && digit < stop; ++digit)
                    refused = *digit == '.' || *digit == '0';
            }
            q = memchr(q, ';', (size_t)(end - q));
        }
        if (length == 4 && !strncasecmp(name, "gzip", 4)) {
            listed = true;
            gzip = !refused;
        } else if (length == 1 && *name == '*') {
            any = !refused;
        }
        cursor = end < limit ? end + 1 : end;
    }
    return listed ? gzip : any;
}

/* Weak comparison of If-None-Match entity tags, as RFC 9110 requires. */
static bool none_match(bare_str header, const char *tag)
{
    size_t size = strlen(tag);
    const char *cursor = header.data, *limit = header.data ? header.data + header.len : NULL;
    while (cursor && cursor < limit) {
        while (cursor < limit && (*cursor == ' ' || *cursor == '\t' || *cursor == ',')) ++cursor;
        if (cursor == limit) break;
        if (*cursor == '*') return true;
        if (limit - cursor > 2 && cursor[0] == 'W' && cursor[1] == '/') cursor += 2;
        if (*cursor != '"') return false;
        const char *close = memchr(cursor + 1, '"', (size_t)(limit - cursor - 1));
        if (!close) return false;
        if ((size_t)(close + 1 - cursor) == size && !memcmp(cursor, tag, size)) return true;
        cursor = close + 1;
    }
    return false;
}

bare_response *bare_asset_reply(bare_request *request, const bare_asset *asset, bool immutable)
{
    const char *etag = asset ? asset->etag : NULL;
    size_t size = etag ? strlen(etag) : 0;
    if (!asset || (asset->data.len && !asset->data.data) || (asset->gzip.len && !asset->gzip.data) ||
        asset->data.len > BARE_ASSET_MAX || asset->gzip.len > BARE_ASSET_MAX ||
        (etag && (size < 3 || size > 256 || etag[0] != '"' || etag[size - 1] != '"' ||
                  memchr(etag + 1, '"', size - 2) || !bare_valid_header("ETag", etag))))
        return bare_error(request, BARE_INVALID);
    bool gzip = asset->gzip.len && accepts_gzip(bare_request_header(request, "Accept-Encoding"));
    char tag[264];
    snprintf(tag, sizeof(tag), "%.*s%s", (int)(size ? size - 1 : 0), etag ? etag : "", gzip ? "-gzip\"" : "\"");
    bool fresh = etag && (request->method == BARE_GET || request->method == BARE_HEAD) &&
                 none_match(bare_request_header(request, "If-None-Match"), tag);
    bare_response *response = bare_reply(request, fresh ? 304 : 200, asset->content_type, BARE_STR(""));
    if (!response) return bare_error(request, BARE_INTERNAL);
    if (!fresh) {
        response->body = gzip ? asset->gzip : asset->data;
        response->body_borrowed = true;
    }
    if ((etag && bare_response_header(response, "ETag", tag) != BARE_OK) ||
        (gzip && !fresh && bare_response_header(response, "Content-Encoding", "gzip") != BARE_OK) ||
        (asset->gzip.len && bare_response_header(response, "Vary", "Accept-Encoding") != BARE_OK))
        return bare_error(request, BARE_INTERNAL);
    /* Protected routes refuse this and keep the private, no-store default. */
    bare_response_header(response, "Cache-Control",
                         immutable ? "public, max-age=31536000, immutable" : "no-cache");
    return response;
}

static bare_status write_window(void *context, bare_str bytes)
{
    int fd = *(int *)context;
    while (bytes.len) {
        ssize_t count = write(fd, bytes.data, bytes.len);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return BARE_IO;
        bytes.data += count;
        bytes.len -= (size_t)count;
    }
    return BARE_OK;
}

bare_response *bare_blob_reply(bare_request *request, const bare_blob_driver *driver, bare_str key,
                               const bare_blob_reply_options *options)
{
    if (!driver || !options) return bare_error(request, BARE_INVALID);
    const bare_file_options file_options = {.content_type = options->content_type, .attachment = options->attachment,
        .etag = options->etag, .private_revalidate = options->private_revalidate};
    bare_local_blobs *local = bare_blob_local(driver);
    if (local) {
        int fd;
        bare_status status = bare_local_blob_open(local, key, &fd);
        return status == BARE_OK ? bare_file_reply(request, fd, &file_options) : bare_error(request, status);
    }
    if (options->size > driver->max_bytes) return bare_error(request, BARE_INVALID);
    size_t offset, length;
    bare_response *response = plan_reply(request, options->size,
        options->max_window ? options->max_window : 1024 * 1024, driver->get_range != NULL,
        &file_options, &offset, &length);
    if (!response || !sending(response)) return response;
    struct bare_file_body *file = file_body(request, -1);
    if (!file) return bare_error(request, BARE_INTERNAL);
    file->length = length;
    response->file = file;
    if (bare_request_method(request) == BARE_HEAD || !length) return response;
    file->fd = bare_request_temporary_file(request);
    if (file->fd < 0) return bare_error(request, BARE_IO);
    bare_status status = response->code == 206 ?
        bare_blob_get_range(driver, request, key, offset, length, write_window, &file->fd) :
        bare_blob_get(driver, request, key, write_window, &file->fd);
    off_t written = status == BARE_OK ? lseek(file->fd, 0, SEEK_CUR) : -1;
    if (status == BARE_OK && (written < 0 || (uintmax_t)written != length)) status = BARE_IO;
    if (status == BARE_BAD_INPUT) status = BARE_IO;
    return status == BARE_OK ? response : bare_error(request, status);
}
