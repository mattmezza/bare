/* Binder, validator, encoder and OpenAPI checks for generated nested contracts. */
#include "contracts.gen.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <yyjson.h>

bool lowercase(bare_str value)
{
    for (size_t i = 0; i < value.len; ++i)
        if (value.data[i] < 'a' || value.data[i] > 'z') return false;
    return true;
}

bool known_zone(bare_str value)
{
    return value.len == 3 && !memcmp(value.data, "UTC", 3);
}

bool even(int64_t value)
{
    return value % 2 == 0;
}

static bare_response *batch(bare_request *request)
{
    message_batch input;
    bare_validation errors;
    bare_status status = message_batch_bind_checked(request, &input, &errors);
    if (status == BARE_BAD_INPUT) return bare_validation_error(request, &errors);
    if (status != BARE_OK) return bare_error(request, status);
    char text[256];
    int length = snprintf(text, sizeof(text), "channel=%lld ids=%zu:%lld tags=%d:%zu topic=%s zone=%d "
        "meta=%s pinned=%d atts=%d:%zu",
        (long long)input.channel, input.ids.count, (long long)input.ids.items[input.ids.count - 1],
        input.has_tags, input.tags.count,
        !input.has_topic ? "absent" : input.topic_null ? "null" : input.topic.data, input.has_zone,
        !input.has_metadata ? "absent" : input.metadata_null ? "null" : input.metadata.event_type.data,
        input.metadata.payload.has_pinned && input.metadata.payload.pinned,
        input.has_attachments, input.attachments.count);
    for (size_t i = 0; i < input.attachments.count; ++i) {
        const message_batch_attachments_item *item = &input.attachments.items[i];
        length += snprintf(text + length, sizeof(text) - (size_t)length, " %s/%s", item->title.data,
            !item->has_priority ? "absent" : item->priority_null ? "null" : item->priority == 2 ? "2" : "?");
    }
    return bare_reply(request, 200, "text/plain", (bare_str){text, (size_t)length});
}

static bare_response *slash(bare_request *request)
{
    slash_command input;
    bare_validation errors;
    bare_status status = slash_command_bind_checked(request, &input, &errors);
    if (status == BARE_BAD_INPUT) return bare_validation_error(request, &errors);
    if (status != BARE_OK) return bare_error(request, status);
    char text[256];
    int length = snprintf(text, sizeof(text), "%s|%s|%s|%s|%d|%zu", input.command.data, input.text.data,
        input.channel_id.data, input.user_id.data, input.has_response_url, input.labels.count);
    return bare_reply(request, 200, "text/plain", (bare_str){text, (size_t)length});
}

static bare_response *filter(bare_request *request)
{
    id_filter input;
    bare_validation errors;
    bare_status status = id_filter_bind_checked(request, &input, &errors);
    if (status == BARE_BAD_INPUT) return bare_validation_error(request, &errors);
    if (status != BARE_OK) return bare_error(request, status);
    char text[64];
    int length = snprintf(text, sizeof(text), "%zu:%lld", input.ids.count,
        (long long)(input.ids.count ? input.ids.items[input.ids.count - 1] : 0));
    return bare_reply(request, 200, "text/plain", (bare_str){text, (size_t)length});
}

static const bare_route routes[] = {
    {.method = BARE_POST, .path = "/channels/{channel}/batch", .access = BARE_PUBLIC, .api = true,
     .input = &message_batch_spec, .output = &message_view_spec, .handler = batch},
    {.method = BARE_POST, .path = "/slash", .access = BARE_PUBLIC, .api = true, .machine = true,
     .input = &slash_command_spec, .output = &message_view_spec, .handler = slash},
    {.method = BARE_GET, .path = "/ids", .access = BARE_PUBLIC, .api = true,
     .input = &id_filter_spec, .output = &message_view_spec, .output_many = true, .handler = filter},
};
static const bare_app app = {.routes = routes, .route_count = sizeof(routes) / sizeof(*routes)};

static void send(bare_method method, const char *target, const char *type, const char *body, int code,
                 const char *expected)
{
    const bare_header headers[] = {{"Content-Type", type}};
    bare_test_input input = {.method = method, .target = target, .headers = headers, .header_count = type ? 1 : 0,
                             .body = body ? (bare_str){body, strlen(body)} : (bare_str){0}};
    bare_test_response response;
    assert(bare_test_request(&app, &input, &response) == BARE_OK);
    if (response.code != code || !strstr(response.body.data, expected)) {
        fprintf(stderr, "%s %s\n  got %d %.*s\n  want %d %s\n", target, body ? body : "", response.code,
                (int)response.body.len, response.body.data, code, expected);
        abort();
    }
    bare_test_response_destroy(&response);
}

static void json(const char *body, int code, const char *expected)
{
    send(BARE_POST, "/channels/7/batch", "application/json", body, code, expected);
}

#define ISSUE(field, code) "{\"field\":\"" field "\",\"source\":\"body\",\"code\":\"" code "\"}"

static void nested_binding(void)
{
    json("{\"ids\":[4,5],\"tags\":[\"a\",\"bc\"],\"topic\":null,\"zone\":\"UTC\","
         "\"metadata\":{\"event_type\":\"task\",\"payload\":{\"pinned\":true,\"blocks\":[{\"a\":{\"b\":[1]}}]}},"
         "\"attachments\":[{\"title\":\"x\",\"priority\":2},{\"title\":\"y\",\"priority\":null}]}", 200,
         "channel=7 ids=2:5 tags=1:2 topic=null zone=1 meta=task pinned=1 atts=1:2 x/2 y/null");
    json("{\"ids\":[1]}", 200, "ids=1:1 tags=0:0 topic=absent zone=0 meta=absent pinned=0 atts=0:0");
    json("{\"ids\":[1],\"topic\":\"Hi\",\"metadata\":null,\"attachments\":[{\"title\":\"t\"}]}", 200,
         "topic=Hi zone=0 meta=null pinned=0 atts=1:1 t/absent");
    json("{\"ids\":[1],\"tags\":[]}", 200, "tags=1:0");

    /* Item counts, item rules and app checks. */
    json("{\"ids\":[1,2,3,4]}", 422, ISSUE("ids", "too_long"));
    json("{\"ids\":[]}", 422, ISSUE("ids", "too_short"));
    json("{}", 422, ISSUE("ids", "required"));
    json("{\"ids\":[1,\"2\"]}", 422, ISSUE("ids", "type"));
    json("{\"ids\":[0]}", 422, ISSUE("ids", "too_small"));
    json("{\"ids\":3}", 422, ISSUE("ids", "type"));
    json("{\"ids\":[1],\"tags\":[\"abcdefghi\"]}", 422, ISSUE("tags", "too_long"));
    json("{\"ids\":[1],\"tags\":[\"ok\",\"Up\"]}", 422, ISSUE("tags", "invalid"));
    json("{\"ids\":[1],\"zone\":\"Mars\"}", 422, ISSUE("zone", "invalid"));
    json("{\"ids\":[1],\"zone\":null}", 422, ISSUE("zone", "type"));
    json("{\"ids\":null}", 422, ISSUE("ids", "type"));

    /* Nested objects: strict by default, opt-out per level, recursive rules. */
    json("{\"ids\":[1],\"metadata\":{\"event_type\":\"a\",\"payload\":{},\"extra\":1}}", 422,
         ISSUE("metadata", "unknown"));
    json("{\"ids\":[1],\"metadata\":{\"payload\":{}}}", 422, ISSUE("metadata.event_type", "required"));
    json("{\"ids\":[1],\"metadata\":{\"event_type\":\"a\"}}", 422, ISSUE("metadata.payload", "required"));
    json("{\"ids\":[1],\"metadata\":{\"event_type\":\"a\",\"event_type\":\"b\",\"payload\":{}}}", 422,
         ISSUE("metadata.event_type", "duplicate"));
    json("{\"ids\":[1],\"metadata\":\"task\"}", 422, ISSUE("metadata", "type"));
    json("{\"ids\":[1],\"metadata\":{\"event_type\":\"a\",\"payload\":{\"pinned\":1}}}", 422,
         ISSUE("metadata.payload.pinned", "type"));
    json("{\"ids\":[1],\"attachments\":[{\"title\":\"a\"},{}]}", 422, ISSUE("attachments[].title", "required"));
    json("{\"ids\":[1],\"attachments\":[{\"title\":\"a\",\"x\":1}]}", 422, ISSUE("attachments", "unknown"));
    json("{\"ids\":[1],\"attachments\":[{\"title\":\"a\",\"priority\":3}]}", 422,
         ISSUE("attachments[].priority", "invalid"));
    json("{\"ids\":[1],\"attachments\":[1]}", 422, ISSUE("attachments", "type"));
    json("{\"ids\":[1],\"attachments\":[{\"title\":\"a\"},{\"title\":\"b\"},{\"title\":\"c\"}]}", 422,
         ISSUE("attachments", "too_long"));
    json("{\"ids\":[1],\"owner\":2}", 422, "{\"source\":\"body\",\"code\":\"unknown\"}");

    /* Ignored values may nest up to 16 levels; deeper documents are malformed. */
    char deep[128];
    for (int arrays = 13; arrays <= 14; ++arrays) {
        int length = snprintf(deep, sizeof(deep), "{\"ids\":[1],\"metadata\":{\"event_type\":\"a\",\"payload\":{\"x\":");
        for (int i = 0; i < arrays; ++i) deep[length++] = '[';
        for (int i = 0; i < arrays; ++i) deep[length++] = ']';
        memcpy(deep + length, "}}}", 4);
        json(deep, arrays == 13 ? 200 : 422, arrays == 13 ? "meta=a" : "{\"source\":\"body\",\"code\":\"malformed\"}");
    }

    /* Machine routes bind form posts; the contract ignores undeclared fields. */
    const char *form = "application/x-www-form-urlencoded";
    send(BARE_POST, "/slash", form, "token=gIkuvaNzQIHg97ATvDxqgjtO&team_id=T0001&team_domain=example"
         "&channel_id=C2147483705&channel_name=test&user_id=U2147483697&user_name=Steve&command=%2Fweather"
         "&text=94070+now&response_url=https%3A%2F%2Fhooks.example%2Fcommands%2F1234&trigger_id=1.2.3",
         200, "/weather|94070 now|C2147483705|U2147483697|1|0");
    send(BARE_POST, "/slash", form, "command=/x&text=&channel_id=C&user_id=U&labels=a&labels=b", 200,
         "/x||C|U|0|2");
    send(BARE_POST, "/slash", form, "command=/x&text=&channel_id=C&user_id=U&labels=a&labels=b&labels=c&labels=d",
         422, ISSUE("labels", "too_long"));
    send(BARE_POST, "/slash", form, "command=/x&text=a&text=b&channel_id=C&user_id=U", 422,
         ISSUE("text", "duplicate"));
    send(BARE_POST, "/slash", form, "text=a&channel_id=C&user_id=U", 422, ISSUE("command", "required"));
    send(BARE_POST, "/slash", "application/json",
         "{\"command\":\"/x\",\"text\":\"\",\"channel_id\":\"C\",\"user_id\":\"U\",\"blocks\":[{\"type\":\"x\"}]}",
         200, "/x||C|U|0|0");
    send(BARE_POST, "/channels/7/batch", form, "ids=1", 422, "\"code\":\"media_type\"");

    /* Repeated query names fill scalar arrays. */
    send(BARE_GET, "/ids?ids=3&ids=9", NULL, NULL, 200, "2:9");
    send(BARE_GET, "/ids", NULL, NULL, 422, "{\"field\":\"ids\",\"source\":\"query\",\"code\":\"required\"}");
    send(BARE_GET, "/ids?ids=1&ids=2&ids=3&ids=4&ids=5", NULL, NULL, 422,
         "{\"field\":\"ids\",\"source\":\"query\",\"code\":\"too_long\"}],");
    send(BARE_GET, "/ids?ids=x", NULL, NULL, 422, "{\"field\":\"ids\",\"source\":\"query\",\"code\":\"type\"}");
    send(BARE_GET, "/ids?ids=1&page=2", NULL, NULL, 422, "{\"source\":\"query\",\"code\":\"unknown\"}");
}

static void validation(void)
{
    bare_validation errors;
    const int64_t ids[] = {1, 2};
    const bare_str tags[] = {BARE_STR("ok"), BARE_STR("NO")};
    const message_batch_attachments_item items[] = {{.title = BARE_STR("a"), .has_priority = true, .priority = 3}};
    message_batch input = {.channel = 1, .ids = {ids, 2}, .has_topic = true, .topic_null = true};
    assert(message_batch_validate(&input, &errors) == BARE_OK && !errors.count);
    input.ids.count = 0;
    input.has_tags = true;
    input.tags = (bare_text_list){tags, 2};
    input.has_attachments = true;
    input.attachments = (message_batch_attachments_list){items, 1};
    input.has_metadata = true;
    assert(message_batch_validate(&input, &errors) == BARE_BAD_INPUT && errors.count == 4);
    assert(!strcmp(errors.issues[0].field, "ids") && errors.issues[0].code == BARE_FIELD_TOO_SHORT);
    assert(!strcmp(errors.issues[1].field, "tags") && errors.issues[1].code == BARE_FIELD_INVALID);
    assert(!strcmp(errors.issues[2].field, "metadata.event_type") && errors.issues[2].code == BARE_FIELD_REQUIRED);
    assert(!strcmp(errors.issues[3].field, "attachments[].priority") && errors.issues[3].code == BARE_FIELD_INVALID);
    input.metadata_null = true;
    input.ids = (bare_i64_list){NULL, 1};
    input.has_tags = input.has_attachments = false;
    assert(message_batch_validate(&input, &errors) == BARE_BAD_INPUT && errors.count == 1 &&
           errors.issues[0].code == BARE_FIELD_REQUIRED);
}

static void encoding(void)
{
    const bare_str tags[] = {BARE_STR("a"), BARE_STR("b")};
    const message_view_reactions_item reactions[] = {{BARE_STR("+1"), 2}, {BARE_STR("eyes"), 0}};
    message_view views[] = {
        {.id = 1, .tags = {tags, 2}, .topic_null = true, .author = {BARE_STR("Ada")},
         .reactions = {reactions, 2}, .has_edited = true, .edited = true},
        {.id = 2, .topic = BARE_STR("Plans"), .author = {BARE_STR("Bo")}},
    };
    size_t length;
    char *text = bare_json_encode(&message_view_spec, &views[0], &length);
    assert(text && !strcmp(text, "{\"id\":1,\"tags\":[\"a\",\"b\"],\"topic\":null,\"author\":{\"name\":\"Ada\"},"
                                 "\"reactions\":[{\"emoji\":\"+1\",\"count\":2},{\"emoji\":\"eyes\",\"count\":0}],"
                                 "\"edited\":true}"));
    free(text);
    text = bare_json_encode(&message_view_spec, &views[1], &length);
    assert(text && !strcmp(text, "{\"id\":2,\"tags\":[],\"topic\":\"Plans\",\"author\":{\"name\":\"Bo\"},"
                                 "\"reactions\":[]}"));
    free(text);
    views[1].tags.count = 5;
    assert(!bare_json_encode(&message_view_spec, &views[1], &length));
    views[1].tags.count = 1;
    assert(!bare_json_encode(&message_view_spec, &views[1], &length));
}

static void expect_schema(yyjson_val *root, const char *pointer, const char *expected)
{
    yyjson_val *value = yyjson_ptr_get(root, pointer);
    char *text = value ? yyjson_val_write(value, 0, NULL) : NULL;
    if (!text || strcmp(text, expected)) {
        fprintf(stderr, "%s\n  got  %s\n  want %s\n", pointer, text ? text : "(missing)", expected);
        abort();
    }
    free(text);
}

static void openapi(void)
{
    size_t length;
    char *document = bare_openapi(&app, "Contracts", &length);
    assert(document);
    yyjson_doc *doc = yyjson_read(document, length, 0);
    assert(doc);
    yyjson_val *root = yyjson_doc_get_root(doc);
    expect_schema(root, "/paths/~1channels~1{channel}~1batch/post/requestBody/content/application~1json/schema",
        "{\"properties\":{"
        "\"ids\":{\"type\":\"array\",\"items\":{\"type\":\"integer\",\"format\":\"int64\",\"minimum\":1},"
            "\"maxItems\":3,\"minItems\":1},"
        "\"tags\":{\"type\":\"array\",\"items\":{\"type\":\"string\",\"x-max-bytes\":8},\"maxItems\":2},"
        "\"topic\":{\"type\":[\"string\",\"null\"],\"x-max-bytes\":40},"
        "\"zone\":{\"type\":\"string\",\"x-max-bytes\":40},"
        "\"metadata\":{\"properties\":{\"event_type\":{\"type\":\"string\",\"x-max-bytes\":32},"
            "\"payload\":{\"properties\":{\"pinned\":{\"type\":\"boolean\"}},\"type\":\"object\"}},"
            "\"type\":[\"object\",\"null\"],\"additionalProperties\":false,\"required\":[\"event_type\",\"payload\"]},"
        "\"attachments\":{\"type\":\"array\",\"items\":{\"properties\":{"
            "\"title\":{\"type\":\"string\",\"x-max-bytes\":20},"
            "\"priority\":{\"type\":[\"integer\",\"null\"],\"format\":\"int64\"}},"
            "\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"title\"]},\"maxItems\":2}},"
        "\"type\":\"object\",\"title\":\"message_batch\",\"additionalProperties\":false,\"required\":[\"ids\"]}");
    assert(!yyjson_ptr_get(root, "/paths/~1channels~1{channel}~1batch/post/requestBody/content/"
                                 "application~1x-www-form-urlencoded"));
    expect_schema(root, "/paths/~1slash/post/requestBody/content/application~1x-www-form-urlencoded/schema/required",
        "[\"command\",\"text\",\"channel_id\",\"user_id\"]");
    assert(!yyjson_ptr_get(root, "/paths/~1slash/post/requestBody/content/application~1json/schema/additionalProperties"));
    expect_schema(root, "/paths/~1ids/get/parameters/0",
        "{\"name\":\"ids\",\"in\":\"query\",\"required\":true,\"schema\":{\"type\":\"array\","
        "\"items\":{\"type\":\"integer\",\"format\":\"int64\",\"minimum\":1},\"maxItems\":3}}");
    expect_schema(root, "/paths/~1ids/get/responses/200/content/application~1json/schema/items/properties/reactions",
        "{\"type\":\"array\",\"items\":{\"properties\":{\"emoji\":{\"type\":\"string\",\"x-max-bytes\":8},"
        "\"count\":{\"type\":\"integer\",\"format\":\"int64\",\"minimum\":0}},\"type\":\"object\","
        "\"additionalProperties\":false,\"required\":[\"emoji\",\"count\"]},\"maxItems\":4}");
    yyjson_doc_free(doc);
    free(document);
}

int main(void)
{
    assert(bare_app_check(&app) == BARE_OK);
    nested_binding();
    validation();
    encoding();
    openapi();
    puts("contracts ok");
    return 0;
}
