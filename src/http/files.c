#include "internal.h"
#include "files.h"
#include "io/spool.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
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

bare_response *bare_file_reply(bare_request *request, int fd, const bare_file_options *options)
{
    struct stat metadata;
    if (fd < 0 || fstat(fd, &metadata) || !S_ISREG(metadata.st_mode) || metadata.st_size < 0 ||
        (uintmax_t)metadata.st_size > SIZE_MAX) {
        if (fd >= 0) close(fd);
        return bare_error(request, BARE_IO);
    }
    struct bare_file_body *file = bare_request_alloc(request, sizeof(*file));
    if (!file || !bare_on_cleanup(request, close_body, file)) {
        close(fd);
        return bare_error(request, BARE_INTERNAL);
    }
    size_t size = (size_t)metadata.st_size;
    *file = (struct bare_file_body){.fd = fd, .length = size};
    const char *etag = options ? options->etag : NULL;
    if (etag && (!bare_valid_header("ETag", etag) || strlen(etag) < 2 ||
        strlen(etag) > 256 || *etag != '"' || etag[strlen(etag) - 1] != '"'))
        return bare_error(request, BARE_INVALID);
    const char *type = options && options->content_type ? options->content_type : "application/octet-stream";
    bare_str match = bare_request_header(request, "If-None-Match");
    bare_str requested = bare_request_header(request, "Range");
    bare_str if_range = bare_request_header(request, "If-Range");
    int code = 200;
    char content_range[96] = {0};
    if (equal(match, "*") || equal(match, etag)) code = 304;
    else if (requested.data && (!if_range.data || equal(if_range, etag))) {
        if (range(requested, size, &file->offset, &file->length)) {
            code = 206;
            snprintf(content_range, sizeof(content_range), "bytes %zu-%zu/%zu", file->offset,
                     file->offset + file->length - 1, size);
        } else {
            code = 416;
            snprintf(content_range, sizeof(content_range), "bytes */%zu", size);
        }
    }
    bare_response *response = bare_reply(request, code, type, BARE_STR(""));
    if (!response || bare_response_header(response, "Accept-Ranges", "bytes") != BARE_OK ||
        (etag && bare_response_header(response, "ETag", etag) != BARE_OK) ||
        (*content_range && bare_response_header(response, "Content-Range", content_range) != BARE_OK))
        return bare_error(request, BARE_INTERNAL);
    bare_status status = disposition(response, options ? options->attachment : NULL);
    if (status != BARE_OK) return bare_error(request, status);
    if (code == 200 || code == 206) response->file = file;
    return response;
}
