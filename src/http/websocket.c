#include "internal.h"
#include "websocket.h"
#include "version.h"

#include <event2/buffer.h>
#include <event2/bufferevent.h>
#include <event2/event.h>
#include <event2/http.h>
#include <event2/http_struct.h>
#include <openssl/evp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <wslay/wslay.h>

enum { WS_BUFFER = 65536, WS_MAX_QUEUED = 32 };

/* One slot of a socket's subscriptions, chained into the topic index bucket. */
typedef struct subscription {
    struct subscription *next;
    bare_ws *ws;
    uint64_t hash;
    size_t length; /* Zero for a free slot. */
    char topic[BARE_WS_TOPIC_BYTES];
} subscription;

struct bare_ws_topics {
    size_t mask;
    subscription *buckets[];
};

struct bare_ws {
    struct bufferevent *transport;
    bare_ws_topics *topics;
    subscription subscriptions[BARE_WS_SUBSCRIPTIONS];
    wslay_event_context_ptr framing;
    const bare_websocket_options *options;
    uint64_t last_read, next_tick, close_at;
    uint16_t status;
    bool failed;
};

const char *bare_websocket_version(void) { return BARE_WSLAY_VERSION; }

bare_response *bare_websocket(bare_request *request, const bare_websocket_options *options)
{
    if (!request || !options || !options->message || options->message_bytes > WS_BUFFER ||
        (options->subprotocol && (strlen(options->subprotocol) > 128 ||
         !bare_valid_header(options->subprotocol, "")))) return NULL;
    if (request->method != BARE_GET)
        return bare_error(request, BARE_BAD_INPUT);
    bare_response *response = bare_reply(request, 200, "text/plain", BARE_STR(""));
    bare_websocket_options *copy = bare_request_alloc(request, sizeof(*copy));
    if (!response || !copy) return NULL;
    *copy = *options;
    if (options->subprotocol) {
        copy->subprotocol = bare_copy(request, (bare_str){options->subprotocol, strlen(options->subprotocol)});
        if (!copy->subprotocol) return NULL;
    }
    response->websocket = copy;
    return response;
}

static bool equals(bare_str value, const char *expected)
{
    return value.data && value.len == strlen(expected) && !memcmp(value.data, expected, value.len);
}

static bool token(bare_str list, const char *expected, bool ignore_case)
{
    size_t length = strlen(expected);
    while (list.len) {
        const char *comma = memchr(list.data, ',', list.len);
        const char *end = comma ? comma : list.data + list.len;
        const char *start = list.data;
        while (start < end && (*start == ' ' || *start == '\t')) ++start;
        while (end > start && (end[-1] == ' ' || end[-1] == '\t')) --end;
        if ((size_t)(end - start) == length &&
            !(ignore_case ? strncasecmp(start, expected, length) : memcmp(start, expected, length))) return true;
        if (!comma) break;
        list.len -= (size_t)(comma + 1 - list.data);
        list.data = comma + 1;
    }
    return false;
}

static bool accept_key(bare_str key, char output[29])
{
    if (!key.data || key.len != 24 || key.data[22] != '=' || key.data[23] != '=') return false;
    unsigned char raw[18], canonical[25];
    if (EVP_DecodeBlock(raw, (const unsigned char *)key.data, 24) != 18 ||
        EVP_EncodeBlock(canonical, raw, 16) != 24 || memcmp(canonical, key.data, 24)) return false;
    char challenge[] = "                        258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    memcpy(challenge, key.data, 24);
    unsigned char digest[20];
    size_t length = 0;
    return EVP_Q_digest(NULL, "SHA1", NULL, challenge, sizeof(challenge) - 1, digest, &length) &&
           length == sizeof(digest) && EVP_EncodeBlock((unsigned char *)output, digest, sizeof(digest)) == 28;
}

static ssize_t receive(wslay_event_context_ptr framing, uint8_t *buffer, size_t length,
                       int flags, void *context)
{
    (void)flags;
    bare_ws *ws = context;
    struct evbuffer *input = bufferevent_get_input(ws->transport);
    if (!evbuffer_get_length(input) || wslay_event_get_queued_msg_count(framing) >= WS_MAX_QUEUED) {
        wslay_event_set_error(framing, WSLAY_ERR_WOULDBLOCK);
        return -1;
    }
    int bytes = evbuffer_remove(input, buffer, length);
    if (bytes < 0) wslay_event_set_error(framing, WSLAY_ERR_CALLBACK_FAILURE);
    if (bytes > 0) ws->last_read = bare_now_ms();
    return bytes;
}

static ssize_t transmit(wslay_event_context_ptr framing, const uint8_t *bytes, size_t length,
                        int flags, void *context)
{
    (void)flags;
    bare_ws *ws = context;
    size_t used = evbuffer_get_length(bufferevent_get_output(ws->transport));
    if (used >= WS_BUFFER) {
        wslay_event_set_error(framing, WSLAY_ERR_WOULDBLOCK);
        return -1;
    }
    if (length > WS_BUFFER - used) length = WS_BUFFER - used;
    if (bufferevent_write(ws->transport, bytes, length)) {
        wslay_event_set_error(framing, WSLAY_ERR_CALLBACK_FAILURE);
        return -1;
    }
    return (ssize_t)length;
}

static void message(wslay_event_context_ptr framing, const struct wslay_event_on_msg_recv_arg *msg,
                    void *context)
{
    (void)framing;
    bare_ws *ws = context;
    if (msg->opcode == WSLAY_TEXT_FRAME || msg->opcode == WSLAY_BINARY_FRAME)
        ws->options->message(ws, ws->options->context,
            msg->opcode == WSLAY_TEXT_FRAME ? BARE_WS_TEXT : BARE_WS_BINARY,
            (bare_str){(const char *)msg->msg, msg->msg_length});
}

static void flush(bare_ws *ws)
{
    if (!ws->failed && wslay_event_want_write(ws->framing) && wslay_event_send(ws->framing) < 0)
        ws->failed = true;
}

static void on_read(struct bufferevent *transport, void *context)
{
    (void)transport;
    bare_ws *ws = context;
    if (wslay_event_want_read(ws->framing) && wslay_event_recv(ws->framing) < 0) ws->failed = true;
    flush(ws);
    if (wslay_event_get_close_received(ws->framing)) {
        ws->status = wslay_event_get_status_code_received(ws->framing);
        if (!ws->close_at) ws->close_at = bare_now_ms() + 1000;
    }
}

static void on_write(struct bufferevent *transport, void *context)
{
    (void)transport;
    flush(context);
}

static void on_event(struct bufferevent *transport, short event, void *context)
{
    (void)transport;
    bare_ws *ws = context;
    if (event & (BEV_EVENT_EOF | BEV_EVENT_ERROR | BEV_EVENT_TIMEOUT)) ws->failed = true;
}

static int handshake(bare_request *request, struct evhttp_request *http, const char *origin,
                     char accepted[29])
{
    bare_str supplied = bare_request_header(request, "Origin");
    if ((supplied.data && !equals(supplied, origin)) ||
        (!supplied.data && bare_request_header(request, "Cookie").data)) return 403;
    if (http->major != 1 || http->minor != 1 || request->body.len ||
        !token(bare_request_header(request, "Connection"), "upgrade", true) ||
        !token(bare_request_header(request, "Upgrade"), "websocket", true) ||
        !equals(bare_request_header(request, "Sec-WebSocket-Version"), "13") ||
        !accept_key(bare_request_header(request, "Sec-WebSocket-Key"), accepted)) return 400;
    const char *protocol = request->response->websocket->subprotocol;
    if (protocol && !token(bare_request_header(request, "Sec-WebSocket-Protocol"), protocol, false)) return 400;
    return 0;
}

int bare_ws_upgrade(bare_request *request, struct evhttp_request *http, const char *origin,
                    bare_ws_topics *topics, bare_ws **out)
{
    char accepted[29];
    int error = handshake(request, http, origin, accepted);
    if (error) return error;
    struct evbuffer *headers = evbuffer_new();
    if (!headers) return 503;
    bare_ws *ws = calloc(1, sizeof(*ws));
    const struct wslay_event_callbacks callbacks = {
        .recv_callback = receive, .send_callback = transmit, .on_msg_recv_callback = message,
    };
    if (!ws || wslay_event_context_server_init(&ws->framing, &callbacks, ws)) {
        free(ws);
        evbuffer_free(headers);
        return 503;
    }
    ws->options = request->response->websocket;
    ws->topics = topics;
    wslay_event_config_set_max_recv_msg_length(ws->framing,
        ws->options->message_bytes ? ws->options->message_bytes : 16384);
    bool ok = evbuffer_add_printf(headers, "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: %s\r\nX-Request-Id: %llu\r\n",
        accepted, (unsigned long long)request->id) >= 0;
    if (ok && ws->options->subprotocol)
        ok = evbuffer_add_printf(headers, "Sec-WebSocket-Protocol: %s\r\n", ws->options->subprotocol) >= 0;
    for (size_t i = 0; ok && i < request->response->header_count; ++i) {
        const bare_header *header = &request->response->headers[i];
        if (strncasecmp(header->name, "Sec-WebSocket-", 14) && strcasecmp(header->name, "Upgrade"))
            ok = evbuffer_add_printf(headers, "%s: %s\r\n", header->name, header->value) >= 0;
    }
    if (ok) ok = evbuffer_add(headers, "\r\n", 2) == 0;
    if (ok) ws->transport = evhttp_request_detach_bufferevent(http);
    if (!ws->transport) {
        wslay_event_context_free(ws->framing);
        free(ws);
        evbuffer_free(headers);
        return 500;
    }
    ws->failed = bufferevent_write_buffer(ws->transport, headers) != 0;
    evbuffer_free(headers);
    ws->last_read = bare_now_ms();
    bufferevent_set_timeouts(ws->transport, NULL, NULL);
    bufferevent_setwatermark(ws->transport, EV_READ, 0, 16384);
    bufferevent_setwatermark(ws->transport, EV_WRITE, WS_BUFFER / 2, 0);
    bufferevent_setcb(ws->transport, on_read, on_write, on_event, ws);
    if (bufferevent_enable(ws->transport, EV_READ | EV_WRITE)) ws->failed = true;
    if (!ws->failed && ws->options->open) ws->options->open(ws, ws->options->context);
    if (evbuffer_get_length(bufferevent_get_input(ws->transport))) on_read(ws->transport, ws);
    flush(ws);
    *out = ws;
    return 0;
}

bare_status bare_ws_send(bare_ws *ws, bare_ws_message_type type, bare_str bytes)
{
    if (!ws || (bytes.len && !bytes.data) || (type != BARE_WS_TEXT && type != BARE_WS_BINARY))
        return BARE_INVALID;
    if (bytes.len > WS_BUFFER) return BARE_TOO_LARGE;
    if (ws->failed || ws->close_at) return BARE_CANCELLED;
    size_t queued = wslay_event_get_queued_msg_length(ws->framing);
    size_t output = evbuffer_get_length(bufferevent_get_output(ws->transport));
    if (queued + output > WS_BUFFER - bytes.len ||
        wslay_event_get_queued_msg_count(ws->framing) >= WS_MAX_QUEUED) return BARE_BUSY;
    struct wslay_event_msg msg = {.opcode = type == BARE_WS_TEXT ? WSLAY_TEXT_FRAME : WSLAY_BINARY_FRAME,
        .msg = (const uint8_t *)(bytes.data ? bytes.data : ""), .msg_length = bytes.len};
    return wslay_event_queue_msg(ws->framing, &msg) ? BARE_INTERNAL : BARE_OK;
}

bare_status bare_ws_close(bare_ws *ws, uint16_t code)
{
    /* Assigned wire codes above the reserved 1004–1006 range. */
    if (!ws || !((code >= 3000 && code <= 4999) || code == 1000 || code == 1001 ||
         (code >= 1002 && code <= 1003) || (code >= 1007 && code <= 1014 && code != 1010))) return BARE_INVALID;
    if (ws->failed || ws->close_at) return BARE_CANCELLED;
    if (wslay_event_queue_close(ws->framing, code, NULL, 0)) return BARE_INTERNAL;
    ws->close_at = bare_now_ms() + 1000;
    ws->status = code;
    return BARE_OK;
}

bare_ws_topics *bare_ws_topics_new(unsigned sockets)
{
    /* Buckets for every socket's full set keep chains short at the limit. */
    size_t count = 16;
    while (count < (size_t)sockets * BARE_WS_SUBSCRIPTIONS) count *= 2;
    bare_ws_topics *topics = calloc(1, sizeof(*topics) + count * sizeof(*topics->buckets));
    if (topics) topics->mask = count - 1;
    return topics;
}

void bare_ws_topics_free(bare_ws_topics *topics) { free(topics); }

static bool valid_topic(bare_str topic)
{
    return topic.data && topic.len && topic.len <= BARE_WS_TOPIC_BYTES;
}

static uint64_t topic_hash(bare_str topic)
{
    uint64_t hash = UINT64_C(14695981039346656037);
    for (size_t i = 0; i < topic.len; ++i) hash = (hash ^ (unsigned char)topic.data[i]) * UINT64_C(1099511628211);
    return hash;
}

static bool same_topic(const subscription *entry, uint64_t hash, bare_str topic)
{
    return entry->length == topic.len && entry->hash == hash && !memcmp(entry->topic, topic.data, topic.len);
}

static void unlink_subscription(bare_ws *ws, subscription *entry)
{
    subscription **link = &ws->topics->buckets[entry->hash & ws->topics->mask];
    while (*link != entry) link = &(*link)->next;
    *link = entry->next;
    entry->length = 0;
}

bare_status bare_ws_subscribe(bare_ws *ws, bare_str topic)
{
    if (!ws || !valid_topic(topic)) return BARE_INVALID;
    uint64_t hash = topic_hash(topic);
    subscription *free_slot = NULL;
    for (size_t i = 0; i < BARE_WS_SUBSCRIPTIONS; ++i) {
        subscription *entry = &ws->subscriptions[i];
        if (!entry->length) {
            if (!free_slot) free_slot = entry;
        } else if (same_topic(entry, hash, topic)) return BARE_OK;
    }
    if (!free_slot) return BARE_BUSY;
    subscription **bucket = &ws->topics->buckets[hash & ws->topics->mask];
    *free_slot = (subscription){.next = *bucket, .ws = ws, .hash = hash, .length = topic.len};
    memcpy(free_slot->topic, topic.data, topic.len);
    *bucket = free_slot;
    return BARE_OK;
}

bare_status bare_ws_unsubscribe(bare_ws *ws, bare_str topic)
{
    if (!ws || !valid_topic(topic)) return BARE_INVALID;
    uint64_t hash = topic_hash(topic);
    for (size_t i = 0; i < BARE_WS_SUBSCRIPTIONS; ++i)
        if (ws->subscriptions[i].length && same_topic(&ws->subscriptions[i], hash, topic))
            unlink_subscription(ws, &ws->subscriptions[i]);
    return BARE_OK;
}

bare_status bare_ws_check_publish(bare_str topic, bare_ws_message_type type, bare_str payload)
{
    if (!valid_topic(topic) || (payload.len && !payload.data) || (type != BARE_WS_TEXT && type != BARE_WS_BINARY))
        return BARE_INVALID;
    return payload.len > WS_BUFFER ? BARE_TOO_LARGE : BARE_OK;
}

/* ponytail: each delivery flushes into the socket's 64 KiB output, so one drain
 * that bursts more than that to a single socket closes it with 1013. Budget the
 * drain per turn if real publishers burst that much. */
void bare_ws_deliver(bare_ws_topics *topics, bare_str topic, bare_ws_message_type type, bare_str payload)
{
    uint64_t hash = topic_hash(topic);
    for (subscription *entry = topics->buckets[hash & topics->mask]; entry; entry = entry->next) {
        if (!same_topic(entry, hash, topic)) continue;
        bare_status status = bare_ws_send(entry->ws, type, payload);
        if (status == BARE_OK) flush(entry->ws);
        else if (status != BARE_CANCELLED) (void)bare_ws_close(entry->ws, 1013);
    }
}

bool bare_ws_tick(bare_ws *ws, uint64_t now, unsigned idle_ms, bool stopping)
{
    if (ws->failed) return false;
    if (!ws->close_at && (stopping || (now >= ws->last_read && now - ws->last_read >= idle_ms)))
        if (bare_ws_close(ws, 1001) != BARE_OK) return false;
    if (!ws->close_at && ws->options->tick && now >= ws->next_tick) {
        ws->next_tick = now + 50;
        ws->options->tick(ws, ws->options->context);
    }
    if (evbuffer_get_length(bufferevent_get_input(ws->transport)) && wslay_event_want_read(ws->framing))
        on_read(ws->transport, ws);
    flush(ws);
    bool drained = !wslay_event_want_write(ws->framing) &&
                   !evbuffer_get_length(bufferevent_get_output(ws->transport));
    return !ws->failed && (!ws->close_at || now < ws->close_at) &&
           (wslay_event_want_read(ws->framing) || !drained);
}

void bare_ws_destroy(bare_ws *ws)
{
    if (!ws) return;
    for (size_t i = 0; i < BARE_WS_SUBSCRIPTIONS; ++i)
        if (ws->subscriptions[i].length) unlink_subscription(ws, &ws->subscriptions[i]);
    uint16_t status = ws->status;
    if (!status && wslay_event_get_close_sent(ws->framing))
        status = wslay_event_get_status_code_sent(ws->framing);
    if (ws->options->close) ws->options->close(ws->options->context, status ? status : 1006);
    bufferevent_free(ws->transport);
    wslay_event_context_free(ws->framing);
    free(ws);
}
