#include "bare_mail.h"
#include "codec/validation.h"
#include "template/render.h"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum {
    SUBJECT_LIMIT = 240,
    BODY_LIMIT = 64 * 1024,
    INLINE_COUNT_LIMIT = 8,
    INLINE_DATA_LIMIT = 1024 * 1024 + 8 * 1024,
};

static bool valid_header(bare_str header, size_t limit)
{
    if (!header.len || header.len > limit || !bare_valid_utf8(header)) return false;
    for (size_t i = 0; i < header.len; ++i) {
        unsigned char c = (unsigned char)header.data[i];
        if (c < 32 || c == 127) return false;
    }
    return true;
}

bool bare_mail_address(bare_str value)
{
    if (!value.data || value.len < 3 || value.len > 254) return false;
    bool at = false;
    for (size_t i = 0; i < value.len; ++i) {
        char ch = value.data[i];
        if (ch == '@' && !at && i && i + 1 < value.len) at = true;
        else if (!ch || !strchr("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz.+_-", ch))
            return false;
    }
    return at;
}

static bare_status valid_bodies(bare_str text, bare_str html)
{
    if (text.len > BODY_LIMIT || html.len > BODY_LIMIT - text.len) return BARE_TOO_LARGE;
    return bare_valid_utf8(text) && bare_valid_utf8(html) ? BARE_OK : BARE_INVALID;
}

static bool equal_bytes(bare_str left, bare_str right)
{
    return left.len == right.len && !memcmp(left.data, right.data, left.len);
}

static bool inline_image_type(bare_str type)
{
    return type.data && (equal_bytes(type, BARE_STR("image/png")) ||
        equal_bytes(type, BARE_STR("image/jpeg")) || equal_bytes(type, BARE_STR("image/gif")) ||
        equal_bytes(type, BARE_STR("image/webp")));
}

static bare_status validate_inline(const bare_mail *mail)
{
    if (!mail->inline_count) return BARE_OK;
    if (mail->inline_count > INLINE_COUNT_LIMIT) return BARE_TOO_LARGE;
    if (!mail->html.len || !mail->inline_parts) return BARE_INVALID;

    size_t remaining = INLINE_DATA_LIMIT;
    for (size_t i = 0; i < mail->inline_count; ++i) {
        const bare_mail_inline *part = &mail->inline_parts[i];
        if (!bare_mail_address(part->content_id) || !inline_image_type(part->content_type) ||
            !part->data.data || !part->data.len) return BARE_INVALID;
        if (part->data.len > remaining) return BARE_TOO_LARGE;
        remaining -= part->data.len;
        for (size_t j = 0; j < i; ++j)
            if (equal_bytes(part->content_id, mail->inline_parts[j].content_id)) return BARE_INVALID;
    }
    return BARE_OK;
}

static bare_status validate(const bare_mail *mail)
{
    if (!mail || !valid_header(mail->from, 254) || !valid_header(mail->to, 254) ||
        !valid_header(mail->subject, SUBJECT_LIMIT)) return BARE_INVALID;
    bare_status status = valid_bodies(mail->body, mail->html);
    return status == BARE_OK ? validate_inline(mail) : status;
}

static void clear(bare_str value)
{
    if (!value.data) return;
    OPENSSL_cleanse((void *)value.data, value.len);
    free((void *)value.data);
}

void bare_mail_content_destroy(bare_mail_content *content)
{
    if (!content) return;
    clear(content->subject);
    clear(content->text);
    clear(content->html);
    *content = (bare_mail_content){0};
}

bare_status bare_mail_render(const bare_mail_template *view, const bare_template_field *fields,
                             size_t count, bare_mail_content *out)
{
    if (!out) return BARE_INVALID;
    *out = (bare_mail_content){0};
    if (!view || (count && !fields) || (!view->html.data && view->html.len)) return BARE_INVALID;
    bare_render_options options = {.limit = SUBJECT_LIMIT};
    bare_status status = bare_render_template(view->subject, &options, fields, count, &out->subject);
    if (status == BARE_OK && !valid_header(out->subject, SUBJECT_LIMIT)) status = BARE_INVALID;
    options.limit = BODY_LIMIT;
    if (status == BARE_OK) status = bare_render_template(view->text, &options, fields, count, &out->text);
    if (status == BARE_OK && view->html.data) {
        options.limit -= out->text.len;
        options.html = true;
        status = bare_render_template(view->html, &options, fields, count, &out->html);
    }
    if (status == BARE_OK) status = valid_bodies(out->text, out->html);
    if (status != BARE_OK) bare_mail_content_destroy(out);
    return status;
}

bare_status bare_mail_send(const bare_mail_driver *driver, const bare_request *request, const bare_mail *mail)
{
    if (!driver || !driver->send) return BARE_INVALID;
    bare_status status = validate(mail);
    if (status != BARE_OK) return status;
    if (request && bare_request_cancelled(request)) return BARE_CANCELLED;
    return driver->send(driver->context, request, mail);
}

typedef struct {
    bare_mail_sink sink;
    void *context;
    bare_status status;
} message_writer;

static void emit(message_writer *writer, bare_str bytes)
{
    if (writer->status == BARE_OK && bytes.len) writer->status = writer->sink(writer->context, bytes);
}

static void header(message_writer *writer, bare_str name, bare_str value)
{
    emit(writer, name);
    emit(writer, value);
    emit(writer, BARE_STR("\r\n"));
}

static void date_header(message_writer *writer)
{
    static const char *const days[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    static const char *const months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                         "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    time_t now = time(NULL);
    struct tm date;
    char value[48];
    if (now == (time_t)-1 || !gmtime_r(&now, &date)) {
        writer->status = BARE_IO;
        return;
    }
    int length = snprintf(value, sizeof(value), "%s, %02d %s %04d %02d:%02d:%02d +0000",
        days[date.tm_wday], date.tm_mday, months[date.tm_mon], date.tm_year + 1900,
        date.tm_hour, date.tm_min, date.tm_sec);
    if (length < 0 || (size_t)length >= sizeof(value)) writer->status = BARE_IO;
    else header(writer, BARE_STR("Date: "), (bare_str){value, (size_t)length});
}

static bool ascii_subject(bare_str subject)
{
    if (subject.len > 69 || memmem(subject.data, subject.len, "=?", 2)) return false;
    for (size_t i = 0; i < subject.len; ++i)
        if ((unsigned char)subject.data[i] >= 128) return false;
    return true;
}

static void subject_header(message_writer *writer, bare_str subject)
{
    if (ascii_subject(subject)) {
        header(writer, BARE_STR("Subject: "), subject);
        return;
    }

    emit(writer, BARE_STR("Subject: "));
    while (subject.len && writer->status == BARE_OK) {
        size_t bytes = subject.len;
        if (bytes > 42) {
            bytes = 42;
            /* A folded encoded word must end at a UTF-8 codepoint boundary. */
            while (((unsigned char)subject.data[bytes] & 0xc0) == 0x80) --bytes;
        }
        unsigned char encoded[57];
        int length = EVP_EncodeBlock(encoded, (const unsigned char *)subject.data, (int)bytes);
        emit(writer, BARE_STR("=?UTF-8?B?"));
        emit(writer, (bare_str){(const char *)encoded, (size_t)length});
        emit(writer, BARE_STR("?=\r\n"));
        subject.data += bytes;
        subject.len -= bytes;
        if (subject.len) emit(writer, BARE_STR(" "));
    }
}

static void line64(message_writer *writer, const unsigned char *bytes, size_t count)
{
    unsigned char encoded[77];
    int length = EVP_EncodeBlock(encoded, bytes, (int)count);
    emit(writer, (bare_str){(const char *)encoded, (size_t)length});
    emit(writer, BARE_STR("\r\n"));
    OPENSSL_cleanse(encoded, sizeof(encoded));
}

static void inline_image(message_writer *writer, const bare_mail_inline *part)
{
    emit(writer, BARE_STR("--bare_related\r\n"));
    header(writer, BARE_STR("Content-Type: "), part->content_type);
    emit(writer, BARE_STR("Content-ID: <"));
    emit(writer, part->content_id);
    emit(writer, BARE_STR(">\r\nContent-Disposition: inline\r\nContent-Transfer-Encoding: base64\r\n\r\n"));
    const unsigned char *data = (const unsigned char *)part->data.data;
    size_t remaining = part->data.len;
    while (remaining && writer->status == BARE_OK) {
        size_t length = remaining > 57 ? 57 : remaining;
        line64(writer, data, length);
        data += length;
        remaining -= length;
    }
}

static void body(message_writer *writer, bare_str type, bare_str value)
{
    header(writer, BARE_STR("Content-Type: "), type);
    emit(writer, BARE_STR("Content-Transfer-Encoding: base64\r\n\r\n"));
    unsigned char line[57];
    size_t used = 0;
    for (size_t i = 0; i < value.len && writer->status == BARE_OK; ++i) {
        unsigned char ch = (unsigned char)value.data[i];
        if (ch == '\r' || ch == '\n') {
            if (ch == '\r' && i + 1 < value.len && value.data[i + 1] == '\n') ++i;
            line[used++] = '\r';
            if (used == sizeof(line)) {
                line64(writer, line, used);
                used = 0;
            }
            ch = '\n';
        }
        line[used++] = ch;
        if (used == sizeof(line)) {
            line64(writer, line, used);
            used = 0;
        }
    }
    if (used) line64(writer, line, used);
    OPENSSL_cleanse(line, sizeof(line));
}

bare_status bare_mail_write(const bare_mail *mail, bare_mail_sink sink, void *context)
{
    if (!sink) return BARE_INVALID;
    bare_status status = validate(mail);
    if (status != BARE_OK) return status;
    if (!bare_mail_address(mail->from) || !bare_mail_address(mail->to)) return BARE_INVALID;

    message_writer writer = {.sink = sink, .context = context};
    date_header(&writer);
    header(&writer, BARE_STR("From: "), mail->from);
    header(&writer, BARE_STR("To: "), mail->to);
    subject_header(&writer, mail->subject);
    emit(&writer, BARE_STR("MIME-Version: 1.0\r\n"));
    if (mail->html.len) {
        /* The boundary contains characters outside the base64 body alphabet. */
        emit(&writer, BARE_STR("Content-Type: multipart/alternative; boundary=\"bare_alt\"\r\n\r\n--bare_alt\r\n"));
    }
    body(&writer, BARE_STR("text/plain; charset=UTF-8"), mail->body);
    if (mail->html.len) {
        emit(&writer, BARE_STR("--bare_alt\r\n"));
        if (mail->inline_count)
            emit(&writer, BARE_STR("Content-Type: multipart/related; type=\"text/html\"; "
                "boundary=\"bare_related\"\r\n\r\n--bare_related\r\n"));
        body(&writer, BARE_STR("text/html; charset=UTF-8"), mail->html);
        for (size_t i = 0; i < mail->inline_count; ++i)
            inline_image(&writer, &mail->inline_parts[i]);
        if (mail->inline_count) emit(&writer, BARE_STR("--bare_related--\r\n"));
        emit(&writer, BARE_STR("--bare_alt--\r\n"));
    }
    return writer.status;
}
