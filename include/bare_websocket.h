#ifndef BARE_WEBSOCKET_H
#define BARE_WEBSOCKET_H

#include "bare.h"

typedef struct bare_ws bare_ws;
typedef enum { BARE_WS_TEXT, BARE_WS_BINARY } bare_ws_message_type;
/* Topic names are opaque bytes, 1 to BARE_WS_TOPIC_BYTES long. A socket holds
 * at most BARE_WS_SUBSCRIPTIONS topics. Published payloads are at most 64 KiB. */
enum { BARE_WS_TOPIC_BYTES = 64, BARE_WS_SUBSCRIPTIONS = 8 };

typedef struct bare_websocket_options {
    const char *subprotocol; /* Optional HTTP token offered by the client. */
    size_t message_bytes;    /* Defaults to 16 KiB, ceiling 64 KiB. */
    void *context;
    void (*open)(bare_ws *, void *);
    void (*message)(bare_ws *, void *, bare_ws_message_type, bare_str);
    void (*tick)(bare_ws *, void *); /* Optional. Runs at most every 50 ms. */
    void (*close)(void *, uint16_t code);
} bare_websocket_options;

/* Worker response for a GET route. The usual app and route guards run first.
 * Options are copied. Context may be request-owned and stays alive until close.
 * A handshake that never completes does not call the callbacks. */
bare_response *bare_websocket(bare_request *, const bare_websocket_options *);
/* Reactor callbacks are serialized. Keep them nonblocking. Message bytes and
 * the session handle are borrowed for the callback. Send copies its payload
 * and returns BARE_BUSY at the outbound limit. Close starts a handshake. */
bare_status bare_ws_send(bare_ws *, bare_ws_message_type, bare_str);
bare_status bare_ws_close(bare_ws *, uint16_t code);
/* Reactor callbacks only (open, message, tick). Subscribing twice is a no-op,
 * a new topic past the cap returns BARE_BUSY and unsubscribing an unknown
 * topic returns BARE_OK. Subscriptions end when the socket closes. To reach
 * one socket from another thread, give it a unique topic such as "user:42". */
bare_status bare_ws_subscribe(bare_ws *, bare_str topic);
bare_status bare_ws_unsubscribe(bare_ws *, bare_str topic);
/* Any thread. Copies topic and payload into the server's publish queue and
 * wakes the reactor, which sends the message to every socket subscribed to the
 * topic when it drains the queue, as bare_ws_send would. A socket over its
 * 64 KiB outbound limit is closed with 1013. Messages are delivered in the
 * order calls return BARE_OK. A full queue (bare_server_options.publish_queue
 * and publish_bytes) returns BARE_BUSY. Once stop begins publish returns
 * BARE_CANCELLED and queued messages are dropped. The handle stays valid
 * until bare_server_destroy: join publishing threads before destroying it. */
bare_status bare_server_publish(bare_server *, bare_str topic, bare_ws_message_type, bare_str payload);
/* bare_server_publish for the request's server, from a worker or reactor.
 * Under bare_test_request it validates the arguments and returns BARE_OK
 * without sending anything. */
bare_status bare_request_publish(const bare_request *, bare_str topic, bare_ws_message_type, bare_str payload);
const char *bare_websocket_version(void);

#endif
