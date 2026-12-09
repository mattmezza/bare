#ifndef BARE_IO_SPOOL_H
#define BARE_IO_SPOOL_H

#include "bare.h"

enum { BARE_SPOOL_CHUNK = 32768 };
typedef struct bare_spool_pool bare_spool_pool;
typedef struct bare_spool bare_spool;

bare_status bare_spool_pool_open(const char *, unsigned, void (*wake)(void *), void *, bare_spool_pool **);
void bare_spool_pool_close(bare_spool_pool *);
bool bare_spool_pool_idle(bare_spool_pool *);
bare_spool *bare_spool_create(bare_spool_pool *);
void bare_spool_discard(bare_spool *);
bare_status bare_spool_submit(bare_spool *, const char *, size_t);
bare_status bare_spool_ready(bare_spool *);
bare_status bare_spool_read(bare_spool *, size_t, char *, size_t, size_t *);
void bare_spool_adopt_download(bare_spool *, int fd);
bare_status bare_spool_queue_read(bare_spool *, size_t, size_t);
int bare_spool_temporary(bare_spool_pool *);
bare_status bare_spool_copy_read(bare_spool *, char *, size_t, size_t *);

#endif
