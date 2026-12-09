#include "bare_contract.h"
#include "bare_files.h"
#include "bare_html.h"
#include "bare_identity.h"
#include "bare_mail.h"
#include "bare_session.h"
#include "bare_url.h"

#include <stdint.h>
#include <string.h>

typedef struct { int64_t id; bool has_id; } meta_item;
typedef struct { const meta_item *items; size_t count; } meta_list;
typedef struct { bare_str note; bool has_note, note_null; meta_list items; bool has_items; } meta;
typedef struct {
    bare_str text;
    bool flag, has_flag;
    bare_text_list tags;
    bool has_tags;
    meta meta;
    bool has_meta, meta_null;
} input;

static const bare_field item_fields[] = {
    {.name = "id", .type = BARE_FIELD_I64, .source = BARE_BODY_FIELD, .offset = offsetof(meta_item, id),
     .presence_offset = offsetof(meta_item, has_id), .path = "meta.items[].id"},
};
static const bare_contract item_contract = {
    .name = "meta_item", .source = __FILE__, .size = sizeof(meta_item), .fields = item_fields, .count = 1,
};
static const bare_field meta_fields[] = {
    {.name = "note", .type = BARE_FIELD_TEXT, .source = BARE_BODY_FIELD, .offset = offsetof(meta, note),
     .presence_offset = offsetof(meta, has_note), .max_bytes = 64, .nullable = true,
     .null_offset = offsetof(meta, note_null), .path = "meta.note"},
    {.name = "items", .type = BARE_FIELD_ARRAY, .source = BARE_BODY_FIELD, .offset = offsetof(meta, items),
     .presence_offset = offsetof(meta, has_items), .item_type = BARE_FIELD_OBJECT, .max_items = 8,
     .object = &item_contract, .path = "meta.items"},
};
static const bare_contract meta_contract = {
    .name = "meta", .source = __FILE__, .size = sizeof(meta), .fields = meta_fields, .count = 2,
    .ignore_unknown = true,
};
static const bare_rules text_rules = {.min_bytes = 1, .nonblank = true};
static const bare_field fields[] = {
    {.name = "text", .type = BARE_FIELD_TEXT, .source = BARE_BODY_FIELD,
     .offset = offsetof(input, text), .presence_offset = SIZE_MAX, .max_bytes = 4096,
     .rules = &text_rules},
    {.name = "flag", .type = BARE_FIELD_BOOL, .source = BARE_BODY_FIELD,
     .offset = offsetof(input, flag), .presence_offset = offsetof(input, has_flag)},
    {.name = "tags", .type = BARE_FIELD_ARRAY, .source = BARE_BODY_FIELD, .offset = offsetof(input, tags),
     .presence_offset = offsetof(input, has_tags), .max_bytes = 16, .item_type = BARE_FIELD_TEXT,
     .min_items = 1, .max_items = 4},
    {.name = "meta", .type = BARE_FIELD_OBJECT, .source = BARE_BODY_FIELD, .offset = offsetof(input, meta),
     .presence_offset = offsetof(input, has_meta), .object = &meta_contract, .nullable = true,
     .null_offset = offsetof(input, meta_null)},
};
static const bare_contract contract = {
    .name = "input", .source = __FILE__, .size = sizeof(input),
    .fields = fields, .count = sizeof(fields) / sizeof(*fields),
};

static bare_response *bind_input(bare_request *request)
{
    input decoded;
    bare_validation errors;
    bare_status status = bare_bind_checked(request, &contract, &decoded, &errors);
    if (status == BARE_BAD_INPUT) return bare_validation_error(request, &errors);
    if (status != BARE_OK) return bare_error(request, status);
    return bare_reply(request, 200, "text/plain", decoded.text);
}

static bare_response *render_template(bare_request *request)
{
    const bare_template content[] = {
        {.name = "fuzz", .content = bare_request_body(request)},
    };
    const bare_html_field defaults[] = {
        {.name = "field", .value = {"<>&\"", 4}},
    };
    return bare_html(request, 200, &(bare_templates){content, 1}, "fuzz", defaults, 1);
}

static bare_response *parse_form(bare_request *request)
{
    const bare_multipart *form;
    bare_status status = bare_multipart_parse(request, 8, &form);
    if (status != BARE_OK) return bare_error(request, status);
    const bare_part *part = bare_multipart_field(form, "data");
    char bytes[16];
    size_t read = 0;
    if (part && bare_part_read(part, 0, bytes, sizeof(bytes), &read) != BARE_OK)
        return bare_error(request, BARE_IO);
    return bare_reply(request, 200, "text/plain", ((bare_str){bytes, read}));
}

static bare_status discard_mail(void *context, bare_str bytes)
{
    (void)context;
    (void)bytes;
    return BARE_OK;
}

static void email(bare_str input, bool subject_input)
{
    const bare_template_field sample = {.name = "field", .value = BARE_STR("Für <Ada>")};
    const bare_mail_template view = {.subject = subject_input ? input : BARE_STR("Mail fuzz"),
        .text = BARE_STR("Hi {{field}}"), .html = subject_input ? BARE_STR("<p>{{field}}</p>") : input};
    bare_mail_content content;
    if (bare_mail_render(&view, &sample, 1, &content) == BARE_OK) {
        const bare_mail mail = {.from = BARE_STR("sender@example.test"), .to = BARE_STR("receiver@example.test"),
            .subject = content.subject, .body = content.text, .html = content.html};
        (void)bare_mail_write(&mail, discard_mail, NULL);
        bare_mail_content_destroy(&content);
    }
}

/* Untrusted text through every builder writer: no raw markup character may
 * survive outside the trusted format, and unsafe URLs become about:invalid. */
static void html_builder(const char *data, size_t size)
{
    char text[1024];
    if (size >= sizeof(text)) size = sizeof(text) - 1;
    memcpy(text, data, size);
    text[size] = '\0';
    bare_buffer page = {0};
    bare_html_format(&page, "%s|%.*s|%5.2s|%c", text, (int)size, data, text, size ? data[0] : 'x');
    bare_html_text_str(&page, (bare_str){data, size});
    bare_html_attr(&page, "title", text);
    bare_html_attr(&page, "href", text);
    if (!page.failed && page.data) {
        for (size_t i = 0; i < page.len; ++i)
            if (strchr("<>'", page.data[i]) && page.data[i]) __builtin_trap();
    }
    bare_buffer_free(&page);
    if (!bare_html_url(&page, text) && strcmp(page.data, "about:invalid")) __builtin_trap();
    bare_buffer_free(&page);
}

static bare_status authorize_form(bare_request *request, bare_access access)
{
    (void)access;
    return bare_request_set_csrf(request,
        BARE_STR("4444444444444444444444444444444444444444444444444444444444444444"));
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (!size || size > 16384) return 0;
    if ((data[0] & 40) == 40) {
        html_builder((const char *)data + 1, size - 1);
        return 0;
    }
    if (data[0] & 32) {
        email((bare_str){(const char *)data + 1, size - 1}, data[0] & 1);
        return 0;
    }
    if (data[0] & 8) {
        bare_verified_identity identity = {.issuer = BARE_STR("https://fixture.invalid"),
            .subject = BARE_STR("tester"), .email = BARE_STR("tester@example.test")};
        (void)bare_identity_broker_time((bare_str){(const char *)data + 1, size - 1}, &identity, 1000);
        return 0;
    }
    static const bare_route routes[] = {
        {.method = BARE_POST, .path = "/bind", .access = BARE_PUBLIC, .handler = bind_input},
        {.method = BARE_POST, .path = "/render", .access = BARE_PUBLIC, .handler = render_template},
        {.method = BARE_POST, .path = "/target/{segment}", .name = "target",
            .access = BARE_PUBLIC, .handler = bind_input},
        {.method = BARE_POST, .path = "/multipart", .access = BARE_PUBLIC, .handler = parse_form},
        {.method = BARE_POST, .path = "/csrf", .access = BARE_SESSION, .handler = bind_input},
    };
    const bare_app app = {.routes = routes, .route_count = sizeof(routes) / sizeof(*routes),
        .protect_session_writes = true, .authorize = authorize_form};
    const char *type = data[0] & 16 ? "multipart/form-data; boundary=example" :
        data[0] & 1 ? "application/json" : "application/x-www-form-urlencoded";
    char target[256] = "/target/";
    size_t length = size - 1 < sizeof(target) - 9 ? size - 1 : sizeof(target) - 9;
    memcpy(target + 8, data + 1, length);
    target[8 + length] = 0;
    const bare_header header[] = {{"Content-Type", type}};
    const char *path = data[0] & 128 ? "/csrf" : data[0] & 16 ? "/multipart" :
        data[0] & 4 ? target : data[0] & 2 ? "/render" : "/bind";
    if (data[0] & 64) {
        const bare_url_param segment = {"segment", {(const char *)data + 1, size - 1}};
        const bare_url_options options = {.path = &segment, .path_count = 1};
        if (bare_url_for(&app, "target", &options, target, sizeof(target), NULL) != BARE_OK) return 0;
        path = target;
    }
    bare_test_input request = {.method = BARE_POST, .target = path, .headers = header,
                               .header_count = 1, .body = {(const char *)data + 1, size - 1}};
    bare_test_response response;
    if (bare_test_request(&app, &request, &response) == BARE_OK)
        bare_test_response_destroy(&response);
    return 0;
}
