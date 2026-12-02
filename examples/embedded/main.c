#include "bare.h"
#include "bare_websocket.h"

#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct {
    pthread_mutex_t mutex;
    bare_host_task task;
    void *argument;
    unsigned count;
    const char *token;
} host_state;

static bare_status dispatch_to_host(void *context, bare_host_task task, void *argument)
{
    host_state *host = context;
    pthread_mutex_lock(&host->mutex);
    bool occupied = host->task != NULL;
    if (!occupied) {
        host->task = task;
        host->argument = argument;
    }
    pthread_mutex_unlock(&host->mutex);
    return occupied ? BARE_BUSY : BARE_OK;
}

static void pump_host(host_state *host)
{
    pthread_mutex_lock(&host->mutex);
    bare_host_task task = host->task;
    void *argument = host->argument;
    host->task = NULL;
    pthread_mutex_unlock(&host->mutex);
    if (task) {
        task(argument);
        fprintf(stderr, "Host updates on main thread: %u\n", host->count);
    }
}

static void increment(void *context)
{
    host_state *host = context;
    ++host->count;
}

static bare_status authorize(bare_request *request, bare_access access)
{
    (void)access;
    bare_str token = bare_request_header(request, "Authorization");
    const host_state *host = bare_request_app_context(request);
    const char *expected = host->token;
    size_t length = strlen(expected);
    if (token.len != length + 7 || memcmp(token.data, "Bearer ", 7)) {
        return BARE_UNAUTHENTICATED;
    }
    unsigned int difference = 0;
    for (size_t i = 0; i < length; ++i) {
        difference |= (unsigned char)(token.data[i + 7] ^ expected[i]);
    }
    return difference ? BARE_UNAUTHENTICATED : BARE_OK;
}

static bare_response *home(bare_request *request)
{
    return bare_reply(request, 200, "text/plain", BARE_STR("bare embedded\n"));
}

static bare_response *update(bare_request *request)
{
    bare_status status = bare_request_dispatch_host(request, increment,
                                                     bare_request_app_context(request));
    return status == BARE_OK ? bare_reply(request, 202, "text/plain", BARE_STR("accepted\n"))
                             : bare_error(request, status);
}

static void echo_message(bare_ws *socket, void *context, bare_ws_message_type type, bare_str payload)
{
    (void)context;
    if (bare_ws_send(socket, type, payload) == BARE_BUSY) (void)bare_ws_close(socket, 1013);
}

static bare_response *echo_upgrade(bare_request *request)
{
    return bare_websocket(request, &(bare_websocket_options){.subprotocol = "echo.v1",
        .message_bytes = 4096, .message = echo_message});
}

int main(void)
{
    const char *token = getenv("BARE_EMBED_TOKEN");
    if (!token || strlen(token) < 32) {
        fputs("Set BARE_EMBED_TOKEN to a random secret of at least 32 characters.\n", stderr);
        return 2;
    }
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGINT);
    sigaddset(&signals, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &signals, NULL);

    host_state host = {.mutex = PTHREAD_MUTEX_INITIALIZER, .token = token};
    static const bare_route routes[] = {
        {.method = BARE_GET, .path = "/", .access = BARE_API_TOKEN, .handler = home},
        {.method = BARE_POST, .path = "/update", .access = BARE_API_TOKEN, .handler = update},
        {.method = BARE_GET, .path = "/ws", .access = BARE_API_TOKEN, .handler = echo_upgrade},
    };
    bare_app app = {.routes = routes, .route_count = sizeof(routes) / sizeof(*routes),
                    .context = &host, .authorize = authorize};
    bare_server_options options = {.listen_address = "127.0.0.1:0",
                                   .dispatch_to_host = dispatch_to_host, .host_context = &host};

    bare_server *server;
    if (bare_server_start(&app, &options, &server) != BARE_OK) return 1;
    puts(bare_server_address(server));
    fflush(stdout);
    struct timespec interval = {.tv_nsec = 10000000};
    while (sigtimedwait(&signals, NULL, &interval) < 0) pump_host(&host);
    bare_status status;
    do {
        pump_host(&host);
        status = bare_server_stop(server, 20);
    } while (status == BARE_DEADLINE);
    if (status != BARE_OK || bare_server_destroy(server) != BARE_OK) return 1;
    pthread_mutex_destroy(&host.mutex);
    return 0;
}
