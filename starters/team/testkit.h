#ifndef APP_TESTKIT_H
#define APP_TESTKIT_H
#include "app.h"

#include <limits.h>

typedef enum { TEST_ANONYMOUS, TEST_OWNER, TEST_MEMBER, TEST_OUTSIDER } app_test_actor;
typedef enum { TEST_API, TEST_BROWSER } app_test_channel;

typedef struct {
    app_state app;
    bare_app routes;
    int64_t now;
    char root[PATH_MAX], database[PATH_MAX], inbox[PATH_MAX];
    char credential[100];
    app_test_channel channel;
} app_test;

/* The caller owns the fixture and keeps it at the same address until close.
 * Open creates a private database and capture inbox under TMPDIR. No sockets
 * are opened. Methods run synchronously on the test thread. */
bare_status app_test_open(app_test *, int64_t now);
void app_test_close(app_test *);
bare_status app_test_advance(app_test *, int64_t seconds);
bare_status app_test_as(app_test *, app_test_actor, app_test_channel);
/* Sends through the real application dispatch path. The caller destroys out.
 * Body encodes JSON (API) or urlencoded form (browser), as in the actual app. */
bare_status app_test_send(app_test *, bare_method, const char *path, bare_str body, bare_test_response *out);
bare_status app_test_send_with_header(app_test *, bare_method, const char *path, bare_str body,
                                       bare_header extra, bare_test_response *out);
bare_status app_test_pending(app_test *, bare_str kind, bare_job *out);
bare_status app_test_run_job(app_test *);
/* Copies one captured message into caller storage, including a terminating NUL. */
bare_status app_test_mail(app_test *, int64_t job_id, char *out, size_t capacity);
/* Seed a previously nonexistent file with the same records as a test fixture. */
bare_status app_test_seed_file(const char *path);
#endif
