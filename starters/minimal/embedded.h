#ifndef APP_EMBEDDED_H
#define APP_EMBEDDED_H
#include "bare_db.h"
#ifdef APP_DATABASE
extern const bare_migration app_migrations[];
extern const size_t app_migration_count;
#endif
#ifdef APP_HTML
#include "bare_files.h"
#include "bare_html.h"
extern const bare_templates app_templates;
extern const bare_str app_css, app_htmx, app_alpine;
extern const bare_asset app_css_asset, app_htmx_asset, app_alpine_asset;
extern const char app_alpine_version[];
#endif
#endif
