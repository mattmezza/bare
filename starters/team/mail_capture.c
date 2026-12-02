#include "app.h"
#include "mail_templates.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <unistd.h>

static bare_status write_mail(void *context, bare_str bytes)
{
    int fd = *(int *)context;
    while (bytes.len) {
        ssize_t result = write(fd, bytes.data, bytes.len);
        if (result < 0 && errno == EINTR) continue;
        if (result <= 0) return BARE_IO;
        bytes.data += result;
        bytes.len -= (size_t)result;
    }
    return BARE_OK;
}

bare_status app_capture_mail(const char *path, int64_t id, const bare_mail *mail)
{
    char destination[64], temporary[80], secret[65];
    if (app_secret(secret) != BARE_OK) return BARE_INTERNAL;
    snprintf(destination, sizeof(destination), "job-%" PRId64 ".eml", id);
    snprintf(temporary, sizeof(temporary), ".%s.tmp", secret);
    int directory = open(path, O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (directory < 0) return BARE_IO;
    int fd = openat(directory, temporary, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) {
        close(directory);
        return BARE_IO;
    }
    bare_status status = bare_mail_write(mail, write_mail, &fd);
    if (status == BARE_OK && fsync(fd)) status = BARE_IO;
    if (close(fd) && status == BARE_OK) status = BARE_IO;
    if (status == BARE_OK && linkat(directory, temporary, directory, destination, 0) && errno != EEXIST)
        status = BARE_IO;
    unlinkat(directory, temporary, 0);
    if (status == BARE_OK && fsync(directory)) status = BARE_IO;
    close(directory);
    return status;
}
