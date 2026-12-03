#include "app.h"

#include <assert.h>
#include <string.h>

int main(void)
{
    app_state state = {0};
    const bare_app app = app_routes(&state);
    bare_test_response response;
    assert(bare_test_request(&app, &(bare_test_input){.method = BARE_GET, .target = "/"}, &response) == BARE_OK);
    assert(response.code == 200 && response.body.len == sizeof("Hello from bare\n") - 1);
    assert(!memcmp(response.body.data, "Hello from bare\n", response.body.len));
    bare_test_response_destroy(&response);
}
