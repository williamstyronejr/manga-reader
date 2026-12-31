#include "picture.h"
#include "fs.h"
#include "zip.h"

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STBI_NO_STDIO
#define STBI_ONLY_PNG
#define STBI_ONLY_BMP
#define STBI_ONLY_GIF
#define STBI_FAILURE_USERMSG
#if defined(__aarch64__) || defined(_M_ARM64)
#define STBI_NEON
#endif
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include <stb_image.h>
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
#include <jpeglib.h>
#include <webp/decode.h>

enum { MAX_FILE = 64 << 20, MAX_PIXELS = 64 << 20 };
// Progressive JPEG files get better with every scan. Usual ones have about ten; there are
// files with thousands, made to keep programs busy.
enum { MAX_SCANS = 100 };

bool picture_is_supported(const char *name)
{
    static const char *const extensions[] = {".jpg", ".jpeg", ".png", ".bmp", ".gif", ".webp"};
    const char *dot = strrchr(name, '.');
    for (size_t i = 0; dot && i < sizeof extensions / sizeof *extensions; i++) {
        const char *a = dot, *b = extensions[i];
        while (*a && (*a | 32) == (*b | 32))
            a++, b++;
        if (!*a && !*b)
            return true;
    }
    return false;
}

bool picture_is_cover(const char *name)
{
    return (strncmp(name, "cover.", 6) == 0 || strncmp(name, "Cover.", 6) == 0) &&
           picture_is_supported(name);
}

const char *picture_type(const unsigned char *file, size_t size)
{
    static const struct {
        const char *start, *type;
        size_t length;
    } types[] = {{"\xFF\xD8\xFF", "jpg", 3}, {"\x89PNG\r\n\x1A\n", "png", 8}, {"GIF8", "gif", 4},
                 {"BM", "bmp", 2}};
    for (size_t i = 0; i < sizeof types / sizeof *types; i++)
        if (size >= 32 && memcmp(file, types[i].start, types[i].length) == 0)
            return types[i].type;
    bool webp = size >= 32 && memcmp(file, "RIFF", 4) == 0 && memcmp(file + 8, "WEBP", 4) == 0;
    return webp ? "webp" : NULL;
}

static bool fits(int w, int h)
{
    return w > 0 && h > 0 && w <= MAX_PIXELS / h;
}

void picture_free(Picture *picture)
{
    for (int i = 0; i < picture->part_count; i++)
        free(picture->parts[i]);
    free(picture->parts);
    *picture = (Picture){0};
}

// Makes room for all of it. `part_rows` is as in PictureWish.
static bool allocate(Picture *picture, int w, int h, int part_rows)
{
    int rows = part_rows ? part_rows : h, count = (h - 1) / rows + 1;
    *picture = (Picture){w, h, calloc((size_t)count, sizeof *picture->parts), 0};
    for (int i = 0; picture->parts && i < count; i++) {
        size_t height = (size_t)(i < count - 1 ? rows : h - i * rows);
        uint32_t *part = malloc((size_t)w * height * sizeof *part);
        if (!part)
            break;
        picture->parts[picture->part_count++] = part;
    }
    if (picture->part_count == count)
        return true;
    picture_free(picture);
    return false;
}

// Takes pixels that are in one piece.
static bool put(Picture *picture, uint32_t *pixels, int w, int h)
{
    *picture = (Picture){w, h, malloc(sizeof *picture->parts), 1};
    if (!picture->parts) {
        free(pixels);
        *picture = (Picture){0};
        return false;
    }
    picture->parts[0] = pixels;
    return true;
}

static void halve(uint32_t *pixels, int *width, int *height)
{
    size_t row = (size_t)*width;
    int w = *width > 1 ? *width / 2 : 1, h = *height > 1 ? *height / 2 : 1;
    size_t right = *width > 1, below = *height > 1 ? row : 0;
    uint32_t *to = pixels;
    for (int y = 0; y < h; y++) {
        const uint32_t *from = pixels + (size_t)y * 2 * row;
        for (int x = 0; x < w; x++, from += 2) {
            uint32_t a = from[0], b = from[right], c = from[below], d = from[below + right];
            uint32_t rb = (a & 0xFF00FF) + (b & 0xFF00FF) + (c & 0xFF00FF) + (d & 0xFF00FF);
            uint32_t g = (a & 0xFF00) + (b & 0xFF00) + (c & 0xFF00) + (d & 0xFF00);
            *to++ = ((rb + 0x020002) >> 2 & 0xFF00FF) | ((g + 0x0200) >> 2 & 0xFF00);
        }
    }
    *width = w;
    *height = h;
}

static bool is_too_large(PictureWish wish, int w, int h)
{
    return wish.is_too_large && (w > 1 || h > 1) && wish.is_too_large(w, h);
}

// Turns a picture in one piece into what was wished for.
static bool finish(Picture *picture, PictureWish wish)
{
    while (is_too_large(wish, picture->width, picture->height))
        halve(picture->parts[0], &picture->width, &picture->height);
    if (!wish.part_rows || picture->height <= wish.part_rows)
        return true;
    Picture whole = *picture;
    bool ok = allocate(picture, whole.width, whole.height, wish.part_rows);
    size_t area = (size_t)whole.width * (size_t)wish.part_rows;
    size_t left = (size_t)whole.width * (size_t)whole.height;
    for (int i = 0; ok && i < picture->part_count; i++, left -= area)
        memcpy(picture->parts[i], whole.parts[0] + (size_t)i * area,
               (left < area ? left : area) * sizeof(uint32_t));
    picture_free(&whole);
    return ok;
}

// ---------------------------------------------------------------- JPEG

typedef struct {
    struct jpeg_decompress_struct jpeg;
    struct jpeg_error_mgr errors;
    struct jpeg_progress_mgr progress;
    jmp_buf failed;
} JpegReader;

static void jpeg_fail(j_common_ptr jpeg)
{
    longjmp(((JpegReader *)jpeg->client_data)->failed, 1);
}

static void jpeg_ignore(j_common_ptr jpeg)
{
    (void)jpeg;
}

static void jpeg_check_scans(j_common_ptr jpeg)
{
    if (((j_decompress_ptr)jpeg)->input_scan_number > MAX_SCANS)
        jpeg_fail(jpeg);
}

// For printing. Most programs, starting with those of Adobe, store how little ink there is.
static void convert_inks(uint32_t *row, int width, bool inverted)
{
    for (int x = 0; x < width; x++) {
        unsigned char ink[4];
        memcpy(ink, &row[x], 4);
        uint32_t color = 0, flip = inverted ? 0 : 255;
        for (int i = 0; i < 3; i++)
            color = color << 8 | ((ink[i] ^ flip) * (ink[3] ^ flip) + 127) / 255;
        row[x] = color;
    }
}

// Reads everything after the header. Errors do not return; see jpeg_fail.
static bool read_jpeg(j_decompress_ptr jpeg, PictureWish wish, Picture *picture)
{
    int w = (int)jpeg->image_width, h = (int)jpeg->image_height;
    if (!fits(w, h) || jpeg->data_precision != 8)
        return false;
    bool inks = jpeg->num_components == 4;
    jpeg->out_color_space = inks ? JCS_CMYK : JCS_EXT_BGRX;
    jpeg->scale_num = jpeg->scale_denom = 1;
    while (jpeg->scale_denom < 8 && is_too_large(wish, w, h)) {
        jpeg->scale_denom *= 2;
        jpeg_calc_output_dimensions(jpeg);
        w = (int)jpeg->output_width;
        h = (int)jpeg->output_height;
    }
    bool whole = is_too_large(wish, w, h); // there is more to do afterwards
    int part_rows = whole ? 0 : wish.part_rows;
    if (!allocate(picture, w, h, part_rows))
        return false;

    jpeg_start_decompress(jpeg);
    int rows = part_rows ? part_rows : h;
    while (jpeg->output_scanline < jpeg->output_height) {
        JSAMPROW to[16];
        int first = (int)jpeg->output_scanline, count = h - first < 16 ? h - first : 16;
        for (int i = 0; i < count; i++)
            to[i] = (JSAMPROW)(picture->parts[(first + i) / rows] +
                               (size_t)((first + i) % rows) * (size_t)w);
        int done = (int)jpeg_read_scanlines(jpeg, to, (JDIMENSION)count);
        for (int i = 0; inks && i < done; i++)
            convert_inks((uint32_t *)(void *)to[i], w, jpeg->saw_Adobe_marker);
    }
    return !whole || finish(picture, wish);
}

static bool load_jpeg(const unsigned char *file, size_t size, PictureWish wish, Picture *picture)
{
    JpegReader reader = {0};
    j_decompress_ptr jpeg = &reader.jpeg;
    jpeg->err = jpeg_std_error(&reader.errors);
    reader.errors.error_exit = jpeg_fail;
    reader.errors.output_message = jpeg_ignore; // damaged files are shown as far as possible
    reader.progress.progress_monitor = jpeg_check_scans;
    jpeg->client_data = &reader;
    if (setjmp(reader.failed)) {
        jpeg_destroy_decompress(jpeg);
        picture_free(picture);
        return false;
    }
    jpeg_create_decompress(jpeg);
    jpeg->progress = &reader.progress;
    jpeg_mem_src(jpeg, file, (unsigned long)size);
    jpeg_read_header(jpeg, TRUE);
    bool ok = read_jpeg(jpeg, wish, picture);
    jpeg_destroy_decompress(jpeg);
    if (!ok)
        picture_free(picture);
    return ok;
}

// ---------------------------------------------------------------- Others

// Puts a picture on white paper.
static void flatten(uint32_t *pixels, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        uint32_t opacity = pixels[i] >> 24, color = 0;
        for (int shift = 16; shift >= 0; shift -= 8)
            color = color << 8 |
                    ((pixels[i] >> shift & 255) * opacity + 255 * (255 - opacity) + 127) / 255;
        pixels[i] = color;
    }
}

static bool load_webp(const unsigned char *file, size_t size, Picture *picture)
{
    WebPBitstreamFeatures info;
    if (WebPGetFeatures(file, size, &info) != VP8_STATUS_OK || !fits(info.width, info.height))
        return false;
    // Not WebPDecodeBGRA, because what it returns has to go to WebPFree.
    size_t count = (size_t)info.width * (size_t)info.height, bytes = count * sizeof(uint32_t);
    uint32_t *pixels = malloc(bytes);
    if (!pixels)
        return false;
    if (!WebPDecodeBGRAInto(file, size, (uint8_t *)pixels, bytes, info.width * 4)) {
        free(pixels);
        return false;
    }
    if (info.has_alpha)
        flatten(pixels, count);
    return put(picture, pixels, info.width, info.height);
}

static bool load_other(const unsigned char *file, size_t size, Picture *picture)
{
    int w, h, channels;
    if (!stbi_info_from_memory(file, (int)size, &w, &h, &channels) || !fits(w, h))
        return false;
    uint32_t *pixels = (uint32_t *)(void *)stbi_load_from_memory(file, (int)size, &w, &h,
                                                                 &channels, 4);
    if (!pixels)
        return false;
    size_t count = (size_t)w * (size_t)h;
    for (size_t i = 0; i < count; i++) { // red comes first there
        uint32_t p = pixels[i];
        pixels[i] = (p & 0xFF00FF00) | (p & 0xFF) << 16 | (p >> 16 & 0xFF);
    }
    if (channels == 2 || channels == 4)
        flatten(pixels, count);
    return put(picture, pixels, w, h);
}

bool picture_decode(const unsigned char *file, size_t size, PictureWish wish, Picture *picture)
{
    *picture = (Picture){0};
    if (size > MAX_FILE)
        return false;
    // By content, because files from the web often have the wrong extension.
    if (size >= 3 && memcmp(file, "\xFF\xD8\xFF", 3) == 0)
        return load_jpeg(file, size, wish, picture);
    bool webp = size >= 12 && memcmp(file, "RIFF", 4) == 0 && memcmp(file + 8, "WEBP", 4) == 0;
    return (webp ? load_webp : load_other)(file, size, picture) && finish(picture, wish);
}

// Frees the file, which may be NULL.
static bool decode_file(unsigned char *file, size_t size, PictureWish wish, Picture *picture)
{
    *picture = (Picture){0};
    bool ok = file && picture_decode(file, size, wish, picture);
    free(file);
    return ok;
}

bool picture_load(const char *path, PictureWish wish, Picture *picture)
{
    size_t size = 0;
    unsigned char *file = fs_read(path, MAX_FILE, &size);
    return decode_file(file, size, wish, picture);
}

bool picture_load_zipped(const char *path, const char *name, PictureWish wish, Picture *picture)
{
    size_t size = 0;
    unsigned char *file = zip_read(path, name, MAX_FILE, &size);
    return decode_file(file, size, wish, picture);
}
