#ifndef APP_DEV_H
#define APP_DEV_H
#include "bare_html.h"

typedef struct { const char *directory, *secret; } app_dev_settings;
/* Each app supplies its immutable development settings. */
app_dev_settings app_dev_config(const bare_request *);

bare_status app_dev_prepare(bare_request *);
const bare_templates *app_dev_templates(bare_request *);
bare_str app_dev_css(bare_request *);
bare_str app_dev_injection(bare_request *);
bare_status app_dev_cookie(bare_request *, bare_response *);
bare_response *app_dev_events(bare_request *);
bare_response *app_dev_script(bare_request *);
#endif
