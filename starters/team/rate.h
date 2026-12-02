#ifndef APP_RATE_H
#define APP_RATE_H
#include "app.h"

typedef enum { APP_RATE_ACCOUNT, APP_RATE_CREDENTIAL, APP_RATE_WORKSPACE } app_rate_scope;
bare_status app_rate_open(app_state *, unsigned requests, unsigned seconds, app_rate_scope, bool shared,
                          bare_rate_limiter **);

#endif
