#include "bare_image.h"

#include <stdlib.h>

void bare_thumbnail_destroy(bare_thumbnail *image)
{
    if (image) {
        free((void *)image->png.data);
        *image = (bare_thumbnail){0};
    }
}

#ifdef BARE_ENABLE_IMAGES
#include <setjmp.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <jpeglib.h>
#include <png.h>

typedef struct {
    const bare_thumbnail_options *options;
    unsigned width, height, source_width, source_height, next_row;
    unsigned char *row, *pixels;
    unsigned channels;
} resizer;

static bool source_allowed(const resizer *shape, uint64_t width, uint64_t height)
{
    return width && height && width <= 8192 && height <= 8192 &&
        width * height <= shape->options->max_pixels;
}

static bare_status prepare_pixels(resizer *shape, unsigned width, unsigned height,
                                  unsigned source_width, unsigned source_height, unsigned channels)
{
    unsigned edge = shape->options->edge;
    unsigned largest = width > height ? width : height;
    if (largest > edge) {
        width = (width * edge + largest / 2) / largest;
        height = (height * edge + largest / 2) / largest;
    }
    shape->width = width ? width : 1;
    shape->height = height ? height : 1;
    shape->source_width = source_width;
    shape->source_height = source_height;
    shape->channels = channels;
    shape->row = malloc((size_t)source_width * channels);
    shape->pixels = malloc((size_t)shape->width * shape->height * channels);
    return shape->row && shape->pixels ? BARE_OK : BARE_INTERNAL;
}

static unsigned source_coordinate(unsigned target, unsigned output, unsigned input)
{
    return ((2 * target + 1) * input) / (2 * output);
}

static void resize_row(resizer *shape, unsigned row)
{
    while (shape->next_row < shape->height &&
        source_coordinate(shape->next_row, shape->height, shape->source_height) == row) {
        unsigned char *destination = shape->pixels + (size_t)shape->next_row * shape->width * shape->channels;
        for (unsigned col = 0; col < shape->width; ++col) {
            unsigned source = source_coordinate(col, shape->width, shape->source_width);
            memcpy(destination + col * shape->channels, shape->row + source * shape->channels, shape->channels);
        }
        ++shape->next_row;
    }
}

static void png_failure(png_structp decoder, png_const_charp message)
{
    (void)message;
    png_longjmp(decoder, 1);
}

static void thumbnail_png_warning(png_structp decoder, png_const_charp message) { (void)decoder; (void)message; }

static bare_status read_png(FILE *file, resizer *shape)
{
    png_structp decoder = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, png_failure, thumbnail_png_warning);
    if (!decoder) return BARE_INTERNAL;
    png_infop info = png_create_info_struct(decoder);
    if (!info) {
        png_destroy_read_struct(&decoder, NULL, NULL);
        return BARE_INTERNAL;
    }
    bare_status status = BARE_BAD_INPUT;
    if (!setjmp(png_jmpbuf(decoder))) {
        png_set_user_limits(decoder, 8192, 8192);
        png_set_chunk_cache_max(decoder, 32);
        png_set_chunk_malloc_max(decoder, 256 * 1024);
        png_set_keep_unknown_chunks(decoder, PNG_HANDLE_CHUNK_NEVER, NULL, 0);
        png_set_crc_action(decoder, PNG_CRC_ERROR_QUIT, PNG_CRC_ERROR_QUIT);
        png_init_io(decoder, file);
        png_read_info(decoder, info);
        unsigned width = png_get_image_width(decoder, info), height = png_get_image_height(decoder, info);
        int color = png_get_color_type(decoder, info);
        bool transparency = png_get_valid(decoder, info, PNG_INFO_tRNS);
        if (!source_allowed(shape, width, height)) {
            status = BARE_TOO_LARGE;
        } else if (png_get_interlace_type(decoder, info) == PNG_INTERLACE_NONE) {
            if (png_get_bit_depth(decoder, info) == 16) png_set_strip_16(decoder);
            if (color == PNG_COLOR_TYPE_PALETTE) png_set_palette_to_rgb(decoder);
            if (color == PNG_COLOR_TYPE_GRAY || color == PNG_COLOR_TYPE_GRAY_ALPHA) {
                png_set_expand_gray_1_2_4_to_8(decoder);
                png_set_gray_to_rgb(decoder);
            }
            if (transparency) png_set_tRNS_to_alpha(decoder);
            else if (!(color & PNG_COLOR_MASK_ALPHA)) png_set_filler(decoder, 0xff, PNG_FILLER_AFTER);
            png_read_update_info(decoder, info);
            status = png_get_rowbytes(decoder, info) == width * 4U ?
                prepare_pixels(shape, width, height, width, height, 4) : BARE_BAD_INPUT;
            if (status == BARE_OK) {
                for (unsigned row = 0; row < height; ++row) {
                    png_read_row(decoder, shape->row, NULL);
                    resize_row(shape, row);
                }
                png_read_end(decoder, info);
            }
        }
    } else status = BARE_BAD_INPUT;
    png_destroy_read_struct(&decoder, &info, NULL);
    return status;
}

typedef struct { struct jpeg_error_mgr base; jmp_buf escape; } jpeg_errors;

static void jpeg_failure(j_common_ptr decoder)
{
    jpeg_errors *errors = (jpeg_errors *)decoder->err;
    longjmp(errors->escape, 1);
}

static void jpeg_message(j_common_ptr decoder, int level)
{
    if (level < 0) jpeg_failure(decoder);
}

static bare_status read_jpeg(FILE *file, resizer *shape)
{
    struct jpeg_decompress_struct *decoder = calloc(1, sizeof(*decoder));
    jpeg_errors errors;
    if (!decoder) return BARE_INTERNAL;
    decoder->err = jpeg_std_error(&errors.base);
    errors.base.error_exit = jpeg_failure;
    errors.base.emit_message = jpeg_message;
    bare_status status = BARE_BAD_INPUT;
    if (!setjmp(errors.escape)) {
        jpeg_create_decompress(decoder);
        decoder->mem->max_memory_to_use = 8 * 1024 * 1024;
        jpeg_stdio_src(decoder, file);
        jpeg_read_header(decoder, TRUE);
        unsigned width = decoder->image_width, height = decoder->image_height;
        if (!source_allowed(shape, width, height)) {
            status = BARE_TOO_LARGE;
        } else if (!jpeg_has_multiple_scans(decoder)) {
            decoder->out_color_space = JCS_RGB;
            unsigned largest = width > height ? width : height;
            decoder->scale_denom = 1;
            while (decoder->scale_denom < 8 && largest / (decoder->scale_denom * 2) >= shape->options->edge)
                decoder->scale_denom *= 2;
            jpeg_start_decompress(decoder);
            if (decoder->output_components == 3) {
                status = prepare_pixels(shape, width, height, decoder->output_width, decoder->output_height, 3);
                if (status == BARE_OK) {
                    for (unsigned row = 0; row < shape->source_height; ++row) {
                        JSAMPROW buffer = shape->row;
                        jpeg_read_scanlines(decoder, &buffer, 1);
                        resize_row(shape, row);
                    }
                    jpeg_finish_decompress(decoder);
                }
            }
        }
    } else status = BARE_BAD_INPUT;
    jpeg_destroy_decompress(decoder);
    free(decoder);
    return status;
}

static bare_status encode_thumbnail(const resizer *shape, bare_thumbnail *result)
{
    if (shape->next_row != shape->height) return BARE_BAD_INPUT;
    png_image image = {.version = PNG_IMAGE_VERSION, .width = shape->width, .height = shape->height,
        .format = shape->channels == 4 ? PNG_FORMAT_RGBA : PNG_FORMAT_RGB};
    png_alloc_size_t length = 0;
    if (!png_image_write_to_memory(&image, NULL, &length, 0, shape->pixels, 0, NULL)) return BARE_INTERNAL;
    if (!length || length > shape->options->max_output) return BARE_TOO_LARGE;
    char *data = malloc(length);
    if (!data) return BARE_INTERNAL;
    if (!png_image_write_to_memory(&image, data, &length, 0, shape->pixels, 0, NULL)) {
        free(data);
        return BARE_INTERNAL;
    }
    *result = (bare_thumbnail){.width = shape->width, .height = shape->height, .png = {data, length}};
    return BARE_OK;
}

bare_status bare_image_thumbnail(int fd, const bare_thumbnail_options *options, bare_thumbnail *out)
{
    if (!out) return BARE_INVALID;
    *out = (bare_thumbnail){0};
    if (!options || !options->edge || options->edge > 512 || !options->max_pixels ||
        options->max_pixels > 24000000 || !options->max_source || options->max_source > 32 * 1024 * 1024 ||
        !options->max_output || options->max_output > 2 * 1024 * 1024) return BARE_INVALID;
    struct stat metadata;
    if (fstat(fd, &metadata) || !S_ISREG(metadata.st_mode) || metadata.st_size <= 0) return BARE_BAD_INPUT;
    if ((uintmax_t)metadata.st_size > options->max_source) return BARE_TOO_LARGE;
    unsigned char signature[8];
    ssize_t count = pread(fd, signature, sizeof(signature), 0);
    if (count < 0) return BARE_IO;
    bool png = count == 8 && !png_sig_cmp(signature, 0, 8);
    bool jpeg = count >= 2 && signature[0] == 0xff && signature[1] == 0xd8;
    if (!png && !jpeg) return BARE_NOT_FOUND;
    int input = dup(fd);
    if (input < 0) return BARE_IO;
    FILE *file = lseek(input, 0, SEEK_SET) == 0 ? fdopen(input, "rb") : NULL;
    if (!file) {
        close(input);
        return BARE_IO;
    }
    resizer shape = {.options = options};
    bare_status status = png ? read_png(file, &shape) : read_jpeg(file, &shape);
    fclose(file);
    if (status == BARE_OK) status = encode_thumbnail(&shape, out);
    free(shape.pixels);
    free(shape.row);
    return status;
}

#define STRING_IMPL(value) #value
#define STRING(value) STRING_IMPL(value)
const char *bare_png_version(void) { return png_get_libpng_ver(NULL); }
#ifdef LIBJPEG_TURBO_VERSION
const char *bare_jpeg_version(void) { return STRING(LIBJPEG_TURBO_VERSION); }
#else
const char *bare_jpeg_version(void) { return STRING(JPEG_LIB_VERSION); }
#endif
#else
bare_status bare_image_thumbnail(int fd, const bare_thumbnail_options *options, bare_thumbnail *out)
{
    (void)fd;
    (void)options;
    if (out) *out = (bare_thumbnail){0};
    return BARE_INVALID;
}
const char *bare_png_version(void) { return NULL; }
const char *bare_jpeg_version(void) { return NULL; }
#endif
