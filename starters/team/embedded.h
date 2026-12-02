#ifndef APP_EMBEDDED_H
#define APP_EMBEDDED_H
#include "bare_db.h"
#ifndef BARE_API_ONLY
#include "bare_html.h"
extern const bare_templates app_templates;
extern const bare_str app_css, app_htmx, app_file_script;
#endif
extern const bare_migration app_migrations[];
extern const size_t app_migration_count;
#endif
