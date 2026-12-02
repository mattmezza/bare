#include "otlp.h"

#include <inttypes.h>
#include <stdio.h>
#include <yyjson.h>

typedef yyjson_mut_doc document;
typedef yyjson_mut_val value;

static value *child(document *doc, value *object, const char *name, bool array)
{
    value *entry = array ? yyjson_mut_arr(doc) : yyjson_mut_obj(doc);
    return yyjson_mut_obj_add_val(doc, object, name, entry) ? entry : NULL;
}

static value *append_object(document *doc, value *array)
{
    value *entry = yyjson_mut_obj(doc);
    return yyjson_mut_arr_append(array, entry) ? entry : NULL;
}

static value *attribute(document *doc, value *attrs, const char *key)
{
    value *entry = append_object(doc, attrs);
    if (!yyjson_mut_obj_add_str(doc, entry, "key", key)) return NULL;
    return child(doc, entry, "value", false);
}

static bool string_attr(document *doc, value *attrs, const char *key, const char *text)
{
    return yyjson_mut_obj_add_str(doc, attribute(doc, attrs, key), "stringValue", text);
}

static bool number_string(document *doc, value *object, const char *key, uint64_t number)
{
    char text[24];
    snprintf(text, sizeof(text), "%" PRIu64, number);
    return yyjson_mut_obj_add_strcpy(doc, object, key, text);
}

static bool int_attr(document *doc, value *attrs, const char *key, uint64_t number)
{
    return number_string(doc, attribute(doc, attrs, key), "intValue", number);
}

static bool add_http(document *doc, value *attrs, const bare_span_record *span)
{
    return string_attr(doc, attrs, "http.request.method", bare_method_name(span->method)) &&
        (!span->route[0] || string_attr(doc, attrs, "http.route", span->route)) &&
        (!span->http_status || int_attr(doc, attrs, "http.response.status_code", (uint64_t)span->http_status)) &&
        int_attr(doc, attrs, "bare.receive.ms", span->receive_ms) &&
        int_attr(doc, attrs, "bare.queue.ms", span->queue_ms) &&
        int_attr(doc, attrs, "bare.handler.ms", span->handler_ms) &&
        int_attr(doc, attrs, "bare.send.ms", span->send_ms) &&
        (!span->cancelled || yyjson_mut_obj_add_bool(doc, attribute(doc, attrs, "bare.cancelled"), "boolValue", true));
}

static bool add_span(document *doc, value *spans, const bare_span_record *span)
{
    value *entry = append_object(doc, spans);
    const char *context = span->context.traceparent;
    bool ok = yyjson_mut_obj_add_strn(doc, entry, "traceId", context + 3, 32) &&
        yyjson_mut_obj_add_strn(doc, entry, "spanId", context + 36, 16) &&
        (!span->parent_span_id[0] || yyjson_mut_obj_add_str(doc, entry, "parentSpanId", span->parent_span_id)) &&
        yyjson_mut_obj_add_str(doc, entry, "name", span->name) &&
        yyjson_mut_obj_add_uint(doc, entry, "kind", span->kind) &&
        number_string(doc, entry, "startTimeUnixNano", span->start_unix_ns) &&
        number_string(doc, entry, "endTimeUnixNano", span->start_unix_ns + span->duration_ns);
    if (ok && span->failed)
        ok = yyjson_mut_obj_add_uint(doc, child(doc, entry, "status", false), "code", 2);
    return ok && (span->kind != BARE_SPAN_SERVER || add_http(doc, child(doc, entry, "attributes", true), span));
}

char *bare_otlp_json(const char *service, const bare_span_record *records, size_t count, size_t *length)
{
    document *doc = yyjson_mut_doc_new(NULL);
    if (!doc) return NULL;
    value *root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    value *first = append_object(doc, child(doc, root, "resourceSpans", true));
    value *resource = child(doc, first, "resource", false);
    value *stream = append_object(doc, child(doc, first, "scopeSpans", true));
    value *scope = child(doc, stream, "scope", false);
    value *spans = child(doc, stream, "spans", true);
    bool ok = string_attr(doc, child(doc, resource, "attributes", true), "service.name", service) &&
        yyjson_mut_obj_add_str(doc, scope, "name", "bare") && spans;
    for (size_t i = 0; ok && i < count; ++i) ok = add_span(doc, spans, &records[i]);
    char *json = ok ? yyjson_mut_write(doc, 0, length) : NULL;
    yyjson_mut_doc_free(doc);
    return json;
}

bool bare_otlp_success(bare_str body)
{
    if (!body.len) return true;
    yyjson_doc *doc = yyjson_read(body.data, body.len, 0);
    yyjson_val *root = yyjson_doc_get_root(doc);
    yyjson_val *partial = yyjson_obj_get(root, "partialSuccess");
    yyjson_val *rejected = yyjson_obj_get(partial, "rejectedSpans");
    bool ok = yyjson_is_obj(root) && (!rejected || (yyjson_is_uint(rejected) && !yyjson_get_uint(rejected)) ||
        (yyjson_is_str(rejected) && yyjson_equals_str(rejected, "0")));
    yyjson_doc_free(doc);
    return ok;
}
