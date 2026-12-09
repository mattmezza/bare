#include "bare.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Make room for size more bytes plus the terminator, or mark the buffer failed. */
static bool reserve(bare_buffer *buffer, size_t size)
{
    if (buffer->failed) return false;
    if (size > BARE_BUFFER_MAX - buffer->len) return !(buffer->failed = true);
    size_t needed = buffer->len + size + 1;
    if (needed <= buffer->capacity) return true;
    size_t capacity = buffer->capacity ? buffer->capacity * 2 : 256;
    if (capacity < needed) capacity = needed;
    if (capacity > BARE_BUFFER_MAX + 1) capacity = BARE_BUFFER_MAX + 1;
    char *data = realloc(buffer->data, capacity);
    if (!data) return !(buffer->failed = true);
    buffer->data = data;
    buffer->capacity = capacity;
    return true;
}

void bare_buffer_append(bare_buffer *buffer, bare_str value)
{
    if (!buffer) return;
    if (value.len && !value.data) {
        buffer->failed = true;
        return;
    }
    if (!reserve(buffer, value.len)) return;
    if (value.len) memcpy(buffer->data + buffer->len, value.data, value.len);
    buffer->len += value.len;
    buffer->data[buffer->len] = '\0';
}

void bare_buffer_printf(bare_buffer *buffer, const char *format, ...)
{
    if (!buffer || buffer->failed) return;
    va_list arguments;
    va_start(arguments, format);
    va_list measure;
    va_copy(measure, arguments);
    int size = format ? vsnprintf(NULL, 0, format, measure) : -1;
    va_end(measure);
    if (size < 0) buffer->failed = true;
    else if (reserve(buffer, (size_t)size)) {
        vsnprintf(buffer->data + buffer->len, (size_t)size + 1, format, arguments);
        buffer->len += (size_t)size;
    }
    va_end(arguments);
}

void bare_buffer_free(bare_buffer *buffer)
{
    if (!buffer) return;
    free(buffer->data);
    *buffer = (bare_buffer){0};
}
