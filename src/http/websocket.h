#ifndef BARE_HTTP_WEBSOCKET_H
#define BARE_HTTP_WEBSOCKET_H

#include "bare_websocket.h"

struct evhttp_request;
/* Reactor-owned index from topic to subscribed sockets. */
typedef struct bare_ws_topics bare_ws_topics;
bare_ws_topics *bare_ws_topics_new(unsigned sockets);
void bare_ws_topics_free(bare_ws_topics *); /* After every socket is destroyed. */
bare_status bare_ws_check_publish(bare_str topic, bare_ws_message_type, bare_str payload);
void bare_ws_deliver(bare_ws_topics *, bare_str topic, bare_ws_message_type, bare_str payload);
int bare_ws_upgrade(bare_request *, struct evhttp_request *, const char *origin, bare_ws_topics *,
                    bare_ws **out);
bool bare_ws_tick(bare_ws *, uint64_t now, unsigned idle_ms, bool stopping);
void bare_ws_destroy(bare_ws *);

#endif
