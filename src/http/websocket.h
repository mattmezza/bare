#ifndef BARE_HTTP_WEBSOCKET_H
#define BARE_HTTP_WEBSOCKET_H

#include "bare_websocket.h"

struct evhttp_request;
int bare_ws_upgrade(bare_request *, struct evhttp_request *, const char *origin, bare_ws **out);
bool bare_ws_tick(bare_ws *, uint64_t now, unsigned idle_ms, bool stopping);
void bare_ws_destroy(bare_ws *);

#endif
