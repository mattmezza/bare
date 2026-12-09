#include "spool.h"

#include <errno.h>
#include <fcntl.h>
#include <openssl/rand.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

struct bare_spool {
    bare_spool_pool *pool;
    bare_spool *next;
    int fd;                     /* Disk-worker-owned until ready. */
    size_t length, written, offset, fetched;
    bool pending, discarded, failed, download;
    char bytes[BARE_SPOOL_CHUNK];
};

struct bare_spool_pool {
    pthread_mutex_t mutex;
    pthread_cond_t ready;
    pthread_t disk;
    int directory;
    unsigned slots, used, pending;
    bool stop;
    void (*wake)(void *);
    void *wake_context;
    bare_spool *head, *tail;
};

static int temporary_file(int directory)
{
    int fd = openat(directory, ".", O_TMPFILE | O_RDWR | O_CLOEXEC, 0600);
    if (fd >= 0) return fd;
    unsigned char random[16];
    if (RAND_bytes(random, sizeof(random)) != 1) return -1;
    static const char hex[] = "0123456789abcdef";
    char name[46] = ".bare-upload-";
    for (size_t i = 0; i < sizeof(random); ++i) {
        name[13 + i * 2] = hex[random[i] >> 4];
        name[14 + i * 2] = hex[random[i] & 15];
    }
    fd = openat(directory, name, O_CREAT | O_EXCL | O_NOFOLLOW | O_RDWR | O_CLOEXEC, 0600);
    if (fd >= 0 && unlinkat(directory, name, 0)) {
        close(fd);
        return -1;
    }
    return fd;
}

int bare_spool_temporary(bare_spool_pool *pool)
{
    return pool && pool->directory >= 0 ? temporary_file(pool->directory) : -1;
}

static bool write_spool(bare_spool *upload)
{
    if (upload->fd < 0) upload->fd = temporary_file(upload->pool->directory);
    if (upload->fd < 0) return false;
    size_t done = 0;
    while (done < upload->length) {
        ssize_t n = write(upload->fd, upload->bytes + done, upload->length - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        done += (size_t)n;
    }
    upload->written += done;
    return true;
}

static bool read_spool(bare_spool *file)
{
    ssize_t count;
    do {
        count = pread(file->fd, file->bytes, file->length, (off_t)file->offset);
    } while (count < 0 && errno == EINTR);
    if (count <= 0) return false;
    file->fetched = (size_t)count;
    return true;
}

static void destroy_locked(bare_spool *upload)
{
    --upload->pool->used;
    if (upload->fd >= 0) close(upload->fd);
    free(upload);
}

static void *disk_worker(void *context)
{
    bare_spool_pool *pool = context;
    pthread_mutex_lock(&pool->mutex);
    for (;;) {
        while (!pool->head && !pool->stop) pthread_cond_wait(&pool->ready, &pool->mutex);
        bare_spool *upload = pool->head;
        if (!upload) break;
        pool->head = upload->next;
        if (!pool->head) pool->tail = NULL;
        bool discard = upload->discarded;
        pthread_mutex_unlock(&pool->mutex);
        bool ok = discard || (upload->download ? read_spool(upload) : write_spool(upload));
        pthread_mutex_lock(&pool->mutex);
        upload->failed = !ok;
        upload->pending = false;
        --pool->pending;
        if (upload->discarded) destroy_locked(upload);
        if (pool->wake) pool->wake(pool->wake_context);
    }
    pthread_mutex_unlock(&pool->mutex);
    return NULL;
}

bare_status bare_spool_pool_open(const char *directory, unsigned slots,
                                void (*wake)(void *), void *context, bare_spool_pool **out)
{
    *out = NULL;
    if (!slots) return BARE_INVALID;
    bare_spool_pool *pool = calloc(1, sizeof(*pool));
    if (!pool) return BARE_INTERNAL;
    pool->slots = slots;
    pool->wake = wake;
    pool->wake_context = context;
    pool->directory = directory ? open(directory, O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW) : -1;
    if (directory) {
        struct stat info;
        if (pool->directory < 0 || fstat(pool->directory, &info) ||
            info.st_uid != geteuid() || (info.st_mode & 0077)) {
            if (pool->directory >= 0) close(pool->directory);
            free(pool);
            return BARE_IO;
        }
    }
    if (pthread_mutex_init(&pool->mutex, NULL)) goto fail_open;
    if (pthread_cond_init(&pool->ready, NULL)) goto fail_mutex;
    if (pthread_create(&pool->disk, NULL, disk_worker, pool)) goto fail_condition;
    *out = pool;
    return BARE_OK;

fail_condition:
    pthread_cond_destroy(&pool->ready);
fail_mutex:
    pthread_mutex_destroy(&pool->mutex);
fail_open:
    if (pool->directory >= 0) close(pool->directory);
    free(pool);
    return BARE_INTERNAL;
}

void bare_spool_pool_close(bare_spool_pool *pool)
{
    if (!pool) return;
    pthread_mutex_lock(&pool->mutex);
    pool->stop = true;
    pthread_cond_signal(&pool->ready);
    pthread_mutex_unlock(&pool->mutex);
    pthread_join(pool->disk, NULL);
    pthread_cond_destroy(&pool->ready);
    pthread_mutex_destroy(&pool->mutex);
    if (pool->directory >= 0) close(pool->directory);
    free(pool);
}

bool bare_spool_pool_idle(bare_spool_pool *pool)
{
    if (!pool) return true;
    pthread_mutex_lock(&pool->mutex);
    bool idle = !pool->pending;
    pthread_mutex_unlock(&pool->mutex);
    return idle;
}

bare_spool *bare_spool_create(bare_spool_pool *pool)
{
    pthread_mutex_lock(&pool->mutex);
    bare_spool *upload = pool->used < pool->slots && !pool->stop ? calloc(1, sizeof(*upload)) : NULL;
    if (upload) {
        upload->pool = pool;
        upload->fd = -1;
        ++pool->used;
    }
    pthread_mutex_unlock(&pool->mutex);
    return upload;
}

static void enqueue_locked(bare_spool *transfer)
{
    bare_spool_pool *pool = transfer->pool;
    transfer->pending = true;
    transfer->next = NULL;
    if (pool->tail) pool->tail->next = transfer;
    else pool->head = transfer;
    pool->tail = transfer;
    ++pool->pending;
    pthread_cond_signal(&pool->ready);
}

void bare_spool_discard(bare_spool *upload)
{
    if (!upload) return;
    bare_spool_pool *pool = upload->pool;
    pthread_mutex_lock(&pool->mutex);
    upload->discarded = true;
    if (!upload->pending) enqueue_locked(upload);
    pthread_mutex_unlock(&pool->mutex);
}

bare_status bare_spool_submit(bare_spool *upload, const char *bytes, size_t length)
{
    if (!upload || !bytes || !length || length > BARE_SPOOL_CHUNK) return BARE_INVALID;
    bare_spool_pool *pool = upload->pool;
    pthread_mutex_lock(&pool->mutex);
    bare_status status = BARE_OK;
    if (upload->failed) status = BARE_IO;
    else if (upload->pending) status = BARE_BUSY;
    else {
        memcpy(upload->bytes, bytes, length);
        upload->length = length;
        enqueue_locked(upload);
    }
    pthread_mutex_unlock(&pool->mutex);
    return status;
}

void bare_spool_adopt_download(bare_spool *transfer, int fd)
{
    transfer->fd = fd;
    transfer->download = true;
}

bare_status bare_spool_queue_read(bare_spool *transfer, size_t offset, size_t length)
{
    if (!length || length > BARE_SPOOL_CHUNK) return BARE_INVALID;
    bare_spool_pool *pool = transfer->pool;
    pthread_mutex_lock(&pool->mutex);
    bare_status status = BARE_OK;
    if (transfer->pending || transfer->fetched) status = BARE_BUSY;
    else if (transfer->failed) status = BARE_IO;
    else {
        transfer->offset = offset;
        transfer->length = length;
        enqueue_locked(transfer);
    }
    pthread_mutex_unlock(&pool->mutex);
    return status;
}

bare_status bare_spool_copy_read(bare_spool *transfer, char *buffer, size_t capacity, size_t *length)
{
    bare_spool_pool *pool = transfer->pool;
    pthread_mutex_lock(&pool->mutex);
    bare_status status = BARE_OK;
    *length = 0;
    if (transfer->pending) status = BARE_BUSY;
    else if (transfer->failed || transfer->fetched > capacity) status = BARE_IO;
    else if (transfer->fetched) {
        memcpy(buffer, transfer->bytes, transfer->fetched);
        *length = transfer->fetched;
        transfer->fetched = 0;
    }
    pthread_mutex_unlock(&pool->mutex);
    return status;
}

bare_status bare_spool_ready(bare_spool *upload)
{
    pthread_mutex_lock(&upload->pool->mutex);
    bare_status status = upload->pending ? BARE_BUSY : upload->failed ? BARE_IO : BARE_OK;
    pthread_mutex_unlock(&upload->pool->mutex);
    return status;
}

bare_status bare_spool_read(bare_spool *upload, size_t offset, char *out, size_t capacity, size_t *read_out)
{
    *read_out = 0;
    if (offset >= upload->written || !capacity) return BARE_OK;
    if (capacity > upload->written - offset) capacity = upload->written - offset;
    ssize_t bytes;
    do {
        bytes = pread(upload->fd, out, capacity, (off_t)offset);
    } while (bytes < 0 && errno == EINTR);
    if (bytes <= 0) return BARE_IO;
    *read_out = (size_t)bytes;
    return BARE_OK;
}
