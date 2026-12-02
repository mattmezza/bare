#ifndef BARE_WEBSOCKET_H
#define BARE_WEBSOCKET_H

#include "bare.h"

typedef struct bare_ws bare_ws;
typedef enum { BARE_WS_TEXT, BARE_WS_BINARY } bare_ws_message_type;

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
const char *bare_websocket_version(void);

#endif
