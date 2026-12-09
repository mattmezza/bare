#include "bare_drivers.h"
#include "bare_webhook.h"
#include "http/files.h"

#include <errno.h>
#include <fcntl.h>
#include <openssl/rand.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool valid_key(bare_str key)
{
    return key.data && key.len && key.len <= 128 && !memchr(key.data, 0, key.len);
}

struct bare_local_blobs { int directory; size_t max_bytes; };

static bool blob_key(bare_str key)
{
    if (!valid_key(key) || key.data[0] == '.') return false;
    for (size_t i = 0; i < key.len; ++i) {
        if (!strchr("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz-_.", key.data[i]))
            return false;
    }
    return true;
}

static bool stop(const bare_request *request)
{
    return request && bare_request_cancelled(request);
}

bare_status bare_blob_put(const bare_blob_driver *driver, const bare_request *request, bare_str key,
                           size_t size, bare_blob_source source, void *context)
{
    if (!driver || !driver->put || !source || !blob_key(key)) return BARE_INVALID;
    if (size > driver->max_bytes) return BARE_TOO_LARGE;
    if (stop(request)) return BARE_CANCELLED;
    return driver->put(driver->context, request, key, size, source, context);
}

bare_status bare_blob_get(const bare_blob_driver *driver, const bare_request *request, bare_str key,
                           bare_blob_sink sink, void *context)
{
    if (!driver || !driver->get || !sink || !blob_key(key)) return BARE_INVALID;
    if (stop(request)) return BARE_CANCELLED;
    return driver->get(driver->context, request, key, sink, context);
}

bare_status bare_blob_get_range(const bare_blob_driver *driver, const bare_request *request, bare_str key,
                                size_t offset, size_t length, bare_blob_sink sink, void *context)
{
    if (!driver || !driver->get_range || !sink || !blob_key(key) || !length || offset > SIZE_MAX - length)
        return BARE_INVALID;
    if (offset + length > driver->max_bytes) return BARE_BAD_INPUT;
    if (stop(request)) return BARE_CANCELLED;
    return driver->get_range(driver->context, request, key, offset, length, sink, context);
}

bare_status bare_blob_remove(const bare_blob_driver *driver, const bare_request *request, bare_str key)
{
    if (!driver || !driver->remove || !blob_key(key)) return BARE_INVALID;
    if (stop(request)) return BARE_CANCELLED;
    return driver->remove(driver->context, request, key);
}

bare_status bare_local_blobs_open(const char *directory, size_t max_bytes, bare_local_blobs **out)
{
    if (!out) return BARE_INVALID;
    *out = NULL;
    if (!directory || !max_bytes || max_bytes > INT64_MAX) return BARE_INVALID;
    int fd = open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return BARE_IO;
    bare_local_blobs *local = malloc(sizeof(*local));
    if (!local) {
        close(fd);
        return BARE_INTERNAL;
    }
    *local = (bare_local_blobs){fd, max_bytes};
    *out = local;
    return BARE_OK;
}

void bare_local_blobs_close(bare_local_blobs *local)
{
    if (!local) return;
    close(local->directory);
    free(local);
}

static bool write_all(int fd, const char *bytes, size_t size)
{
    while (size) {
        ssize_t count = write(fd, bytes, size);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        size -= (size_t)count;
        bytes += count;
    }
    return true;
}

static bare_status receive_blob(int fd, const bare_request *request, size_t size,
                                bare_blob_source source, void *context)
{
    char buffer[8192];
    while (size) {
        if (stop(request)) return BARE_CANCELLED;
        size_t capacity = size < sizeof(buffer) ? size : sizeof(buffer);
        size_t count = 0;
        bare_status status = source(context, buffer, capacity, &count);
        if (status != BARE_OK) return status;
        if (!count || count > capacity) return BARE_BAD_INPUT;
        if (!write_all(fd, buffer, count)) return BARE_IO;
        size -= count;
    }
    return BARE_OK;
}

static bare_status local_put(void *handle, const bare_request *request, bare_str key, size_t size,
                             bare_blob_source source, void *context)
{
    bare_local_blobs *local = handle;
    unsigned char random[16];
    if (RAND_bytes(random, sizeof(random)) != 1) return BARE_INTERNAL;
    char temporary[34] = ".";
    char name[129] = {0};
    memcpy(name, key.data, key.len);
    for (size_t i = 0; i < sizeof(random); ++i) snprintf(temporary + 1 + i * 2, 3, "%02x", random[i]);
    int fd = openat(local->directory, temporary, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return BARE_IO;
    bare_status status = receive_blob(fd, request, size, source, context);
    if (status == BARE_OK && fsync(fd)) status = BARE_IO;
    if (close(fd) && status == BARE_OK) status = BARE_IO;
    if (status == BARE_OK && stop(request)) status = BARE_CANCELLED;
    if (status == BARE_OK) {
        if (renameat(local->directory, temporary, local->directory, name) || fsync(local->directory))
            status = BARE_IO;
    }
    if (status != BARE_OK) unlinkat(local->directory, temporary, 0);
    return status;
}

bare_status bare_local_blob_open(bare_local_blobs *local, bare_str key, int *out)
{
    if (!out) return BARE_INVALID;
    *out = -1;
    if (!local || !blob_key(key)) return BARE_INVALID;
    char name[129] = {0};
    memcpy(name, key.data, key.len);
    int fd = openat(local->directory, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return errno == ENOENT ? BARE_NOT_FOUND : BARE_IO;
    struct stat info;
    bare_status status = BARE_OK;
    if (fstat(fd, &info) || !S_ISREG(info.st_mode) || info.st_size < 0) status = BARE_IO;
    else if ((uint64_t)info.st_size > local->max_bytes) status = BARE_TOO_LARGE;
    if (status == BARE_OK) *out = fd;
    else close(fd);
    return status;
}

bare_status bare_local_blob_remove(bare_local_blobs *local, bare_str key)
{
    if (!local || !blob_key(key)) return BARE_INVALID;
    char name[129] = {0};
    memcpy(name, key.data, key.len);
    if (unlinkat(local->directory, name, 0)) return errno == ENOENT ? BARE_NOT_FOUND : BARE_IO;
    return fsync(local->directory) == 0 ? BARE_OK : BARE_IO;
}

static bare_status send_blob(int fd, const bare_request *request, size_t offset, size_t length,
                             bare_blob_sink sink, void *context)
{
    char output[8192];
    while (length) {
        if (stop(request)) return BARE_CANCELLED;
        ssize_t count = pread(fd, output, length < sizeof(output) ? length : sizeof(output), (off_t)offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return BARE_IO;
        bare_status status = sink(context, (bare_str){output, (size_t)count});
        if (status != BARE_OK) return status;
        offset += (size_t)count;
        length -= (size_t)count;
    }
    return BARE_OK;
}

static bare_status local_get_range(void *handle, const bare_request *request, bare_str key, size_t offset,
                                   size_t length, bare_blob_sink sink, void *context)
{
    int fd;
    bare_status status = bare_local_blob_open(handle, key, &fd);
    if (status != BARE_OK) return status;
    struct stat info;
    if (fstat(fd, &info)) status = BARE_IO;
    else if (!length) length = (size_t)info.st_size;
    else if (offset + length > (size_t)info.st_size) status = BARE_BAD_INPUT;
    if (status == BARE_OK) status = send_blob(fd, request, offset, length, sink, context);
    close(fd);
    return status;
}

static bare_status local_get(void *handle, const bare_request *request, bare_str key,
                             bare_blob_sink sink, void *context)
{
    return local_get_range(handle, request, key, 0, 0, sink, context);
}

static bare_status local_remove(void *context, const bare_request *request, bare_str key)
{
    (void)request;
    return bare_local_blob_remove(context, key);
}

bare_blob_driver bare_local_blobs_interface(bare_local_blobs *local)
{
    return (bare_blob_driver){.context = local, .put = local_put, .get = local_get,
        .max_bytes = local->max_bytes, .remove = local_remove, .get_range = local_get_range};
}

bare_local_blobs *bare_blob_local(const bare_blob_driver *driver)
{
    return driver && driver->get == local_get ? driver->context : NULL;
}

#ifndef BARE_ENABLE_CURL
bare_status bare_curl_s3(const bare_s3_options *options, bare_blob_driver *driver)
{
    (void)options;
    if (driver) *driver = (bare_blob_driver){0};
    return BARE_INVALID;
}

bare_status bare_curl_smtp(const bare_curl_endpoint *options, bare_mail_driver *driver)
{
    (void)options;
    if (driver) *driver = (bare_mail_driver){0};
    return BARE_INVALID;
}

bare_status bare_curl_smtp_check(const bare_curl_endpoint *options)
{
    (void)options;
    return BARE_INVALID;
}

const char *bare_curl_version(void) { return NULL; }
bare_status bare_curl_init(void) { return BARE_INVALID; }
void bare_curl_cleanup(void) {}

bare_status bare_curl_webhook(const bare_curl_endpoint *config, bare_webhook_driver *driver)
{
    (void)config;
    if (driver) *driver = (bare_webhook_driver){0};
    return BARE_INVALID;
}
#endif
