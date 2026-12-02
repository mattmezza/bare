#include "internal.h"
#include "bare_files.h"

#include <string.h>
#include <strings.h>

enum { MAX_BOUNDARY = 70, MAX_PART_HEADERS = 2048, WINDOW = 8192 };

struct bare_part {
    const bare_request *request;
    bare_str name, filename, content_type;
    size_t offset, size;
};

struct bare_multipart {
    size_t count;
    bare_part parts[];
};

typedef struct {
    const bare_request *request;
    size_t offset, length, total;
    char data[WINDOW];
} multipart_reader;

static bool same(bare_str value, const char *literal)
{
    size_t size = strlen(literal);
    return value.len == size && !strncasecmp(value.data, literal, size);
}

static bool token(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || (c && strchr("!#$%&'*+-.^_`|~", c));
}

static void whitespace(bare_str *text)
{
    while (text->len && (text->data[0] == ' ' || text->data[0] == '\t')) {
        ++text->data;
        --text->len;
    }
}

static bare_str word(bare_str *text)
{
    size_t n = 0;
    while (n < text->len && token((unsigned char)text->data[n])) ++n;
    bare_str value = {text->data, n};
    text->data += n;
    text->len -= n;
    return value;
}

static bool take(bare_str *text, char ch)
{
    if (!text->len || text->data[0] != ch) return false;
    ++text->data;
    --text->len;
    return true;
}

static bool parameter(bare_str *line, bare_str *key, bare_str *value)
{
    if (!take(line, ';')) return false;
    whitespace(line);
    *key = word(line);
    whitespace(line);
    if (!key->len || !take(line, '=')) return false;
    whitespace(line);
    if (!take(line, '"')) {
        *value = word(line);
        return value->len != 0;
    }
    const char *start = line->data;
    size_t n = 0;
    while (n < line->len && start[n] != '"') {
        unsigned char c = (unsigned char)start[n++];
        if (c < 32 || c == 127) return false;
        if (c == '\\') {
            if (n == line->len || (start[n] != '"' && start[n] != '\\')) return false;
            ++n;
        }
    }
    if (n == line->len) return false;
    *value = (bare_str){start, n};
    line->data += n + 1;
    line->len -= n + 1;
    return true;
}

static bool boundary(bare_str media, bare_str *result)
{
    if (media.len < 19 || strncasecmp(media.data, "multipart/form-data", 19)) return false;
    media.data += 19;
    media.len -= 19;
    whitespace(&media);
    while (media.len) {
        bare_str key, value;
        if (!parameter(&media, &key, &value) || !same(key, "boundary") || result->data ||
            !value.len || value.len > MAX_BOUNDARY || value.data[value.len - 1] == ' ') return false;
        for (size_t i = 0; i < value.len; ++i) {
            unsigned char c = (unsigned char)value.data[i];
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                  (c && strchr("'()+_,-./:=? ", c)))) return false;
        }
        *result = value;
        whitespace(&media);
    }
    return result->len != 0;
}

static bare_status fill(multipart_reader *reader, size_t consumed)
{
    reader->offset += consumed;
    reader->length -= consumed;
    if (consumed) memmove(reader->data, reader->data + consumed, reader->length);
    while (reader->length < WINDOW && reader->length < reader->total - reader->offset) {
        size_t count;
        bare_status status = bare_upload_read(reader->request, reader->offset + reader->length,
                                            reader->data + reader->length, WINDOW - reader->length, &count);
        if (status != BARE_OK) return status;
        if (!count || count > reader->total - reader->offset - reader->length) return BARE_IO;
        reader->length += count;
    }
    return BARE_OK;
}

static bare_str copy_parameter(bare_request *request, bare_str value)
{
    if (!value.data) return (bare_str){0};
    char *copy = bare_request_alloc(request, value.len + 1);
    if (!copy) return (bare_str){0};
    size_t n = 0;
    for (size_t i = 0; i < value.len; ++i) {
        if (value.data[i] == '\\') ++i;
        copy[n++] = value.data[i];
    }
    copy[n] = 0;
    return (bare_str){copy, n};
}

static bare_status disposition(bare_request *request, bare_str line, bare_part *part)
{
    if (part->name.data || !same(word(&line), "form-data")) return BARE_BAD_INPUT;
    bare_str name = {0}, filename = {0};
    whitespace(&line);
    while (line.len) {
        bare_str key, value;
        if (!parameter(&line, &key, &value)) return BARE_BAD_INPUT;
        if (same(key, "name") && !name.data && value.len && value.len <= 80) name = value;
        else if (same(key, "filename") && !filename.data && value.len <= 255) filename = value;
        else return BARE_BAD_INPUT;
        whitespace(&line);
    }
    if (!name.data) return BARE_BAD_INPUT;
    part->name = copy_parameter(request, name);
    part->filename = copy_parameter(request, filename);
    return part->name.data && (!filename.data || part->filename.data) ? BARE_OK : BARE_INTERNAL;
}

static bare_status part_header(bare_request *request, bare_str line, bare_part *part)
{
    bare_str header = word(&line);
    if (!header.len || !take(&line, ':')) return BARE_BAD_INPUT;
    whitespace(&line);
    for (size_t i = 0; i < line.len; ++i) {
        unsigned char c = (unsigned char)line.data[i];
        if ((c < 32 && c != '\t') || c == 127) return BARE_BAD_INPUT;
    }
    if (same(header, "Content-Disposition")) return disposition(request, line, part);
    if (!same(header, "Content-Type") || part->content_type.data || !line.len || line.len > 255 ||
        (line.len >= 10 && !strncasecmp(line.data, "multipart/", 10))) return BARE_BAD_INPUT;
    const char *copy = bare_copy(request, line);
    if (!copy) return BARE_INTERNAL;
    part->content_type = (bare_str){copy, line.len};
    return BARE_OK;
}

static bare_status headers(bare_request *request, multipart_reader *reader, bare_part *part)
{
    const char *end = memmem(reader->data, reader->length, "\r\n\r\n", 4);
    if (!end || (size_t)(end - reader->data) > MAX_PART_HEADERS) return BARE_BAD_INPUT;
    const char *line = reader->data;
    while (line < end) {
        const char *next = memmem(line, (size_t)(end + 2 - line), "\r\n", 2);
        if (!next) return BARE_BAD_INPUT;
        bare_status status = part_header(request, (bare_str){line, (size_t)(next - line)}, part);
        if (status != BARE_OK) return status;
        line = next + 2;
    }
    return part->name.data ? fill(reader, (size_t)(end - reader->data) + 4) : BARE_BAD_INPUT;
}

static bare_status body(multipart_reader *reader, bare_str marker, bare_part *part, bool *final)
{
    part->offset = reader->offset;
    for (;;) {
        size_t searched = 0;
        while (reader->length - searched >= marker.len + 2) {
            const char *match = memmem(reader->data + searched, reader->length - searched - 2,
                                       marker.data, marker.len);
            if (!match) break;
            size_t index = (size_t)(match - reader->data);
            size_t end = index + marker.len;
            if (!memcmp(reader->data + end, "\r\n", 2)) {
                part->size = reader->offset + index - part->offset;
                return fill(reader, end + 2);
            }
            if (!memcmp(reader->data + end, "--", 2)) {
                size_t remaining = reader->total - reader->offset - end - 2;
                if (!remaining || (remaining == 2 && end + 4 <= reader->length &&
                                   !memcmp(reader->data + end + 2, "\r\n", 2))) {
                    part->size = reader->offset + index - part->offset;
                    *final = true;
                    return BARE_OK;
                }
            }
            searched = index + 1;
        }
        if (reader->length == reader->total - reader->offset) return BARE_BAD_INPUT;
        bare_status status = fill(reader, reader->length - marker.len - 3);
        if (status != BARE_OK) return status;
    }
}

bare_status bare_multipart_parse(bare_request *request, size_t max_parts, const bare_multipart **out)
{
    if (!out) return BARE_INVALID;
    *out = NULL;
    if (!request || !max_parts || max_parts > 32) return BARE_INVALID;
    if (request->multipart) {
        if (request->multipart->count > max_parts) return BARE_TOO_LARGE;
        *out = request->multipart;
        return BARE_OK;
    }
    bare_str delimiter = {0};
    if (!boundary(bare_request_header(request, "Content-Type"), &delimiter)) return BARE_BAD_INPUT;
    multipart_reader reader = {.request = request, .total = bare_upload_size(request)};
    char marker[MAX_BOUNDARY + 4] = "\r\n--";
    memcpy(marker + 4, delimiter.data, delimiter.len);
    size_t prefix = delimiter.len + 2;
    bare_status status = fill(&reader, 0);
    if (status != BARE_OK) return status;
    if (reader.length < prefix + 2 || memcmp(reader.data, marker + 2, prefix) ||
        memcmp(reader.data + prefix, "\r\n", 2)) return BARE_BAD_INPUT;
    status = fill(&reader, prefix + 2);
    if (status != BARE_OK) return status;
    bare_multipart *form = bare_request_alloc(request, sizeof(*form) + max_parts * sizeof(form->parts[0]));
    if (!form) return BARE_INTERNAL;
    form->count = 0;
    bool final = false;
    while (!final) {
        if (form->count == max_parts) return BARE_TOO_LARGE;
        bare_part *part = &form->parts[form->count];
        *part = (bare_part){.request = request};
        status = headers(request, &reader, part);
        if (status != BARE_OK) return status;
        if (bare_multipart_field(form, part->name.data)) return BARE_BAD_INPUT;
        status = body(&reader, (bare_str){marker, delimiter.len + 4}, part, &final);
        if (status != BARE_OK) return status;
        ++form->count;
    }
    request->multipart = form;
    *out = form;
    return BARE_OK;
}

const bare_part *bare_multipart_field(const bare_multipart *form, const char *name)
{
    if (!form || !name) return NULL;
    for (size_t i = 0; i < form->count; ++i)
        if (!strcmp(form->parts[i].name.data, name)) return &form->parts[i];
    return NULL;
}

size_t bare_multipart_count(const bare_multipart *form) { return form ? form->count : 0; }
bare_str bare_part_filename(const bare_part *part) { return part ? part->filename : (bare_str){0}; }
bare_str bare_part_content_type(const bare_part *part) { return part ? part->content_type : (bare_str){0}; }
size_t bare_part_size(const bare_part *part) { return part ? part->size : 0; }

bare_status bare_part_read(const bare_part *part, size_t offset, char *out, size_t capacity, size_t *count)
{
    if (!count) return BARE_INVALID;
    *count = 0;
    if (!part || (capacity && !out)) return BARE_INVALID;
    if (offset >= part->size || !capacity) return BARE_OK;
    size_t length = part->size - offset;
    return bare_upload_read(part->request, part->offset + offset, out,
                            length < capacity ? length : capacity, count);
}

typedef struct { const bare_part *part; size_t offset; } part_source;

static bare_status read_part(void *context, char *out, size_t capacity, size_t *count)
{
    part_source *source = context;
    bare_status status = bare_part_read(source->part, source->offset, out, capacity, count);
    if (status == BARE_OK) source->offset += *count;
    return status;
}

bare_status bare_part_to_blob(const bare_part *part, const bare_blob_driver *driver, bare_str key)
{
    if (!part) return BARE_INVALID;
    part_source source = {.part = part};
    return bare_blob_put(driver, part->request, key, part->size, read_part, &source);
}
