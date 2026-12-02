#ifndef BARE_CURL_INTERNAL_H
#define BARE_CURL_INTERNAL_H

#include "bare_drivers.h"
#include <curl/curl.h>

bool bare_curl_configure(CURL *, const bare_curl_endpoint *, const char *url,
                         const char *protocol, const bare_request *);
bare_status bare_curl_result(CURLcode, const bare_request *);

#endif
