#include "picture.h"
#include "fs.h"
#include "zip.h"

#include <stdlib.h>
#include <string.h>

#define STBI_NO_STDIO
#define STBI_ONLY_JPEG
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
#include <webp/decode.h>

enum { MAX_FILE = 64 << 20, MAX_PIXELS = 64 << 20 };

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

// Puts a picture with red, green, blue and opacity on white paper. The result
// takes the same memory, with a quarter of it unused.
static void flatten(unsigned char *pixels, int w, int h)
{
    const unsigned char *from = pixels;
    unsigned char *to = pixels;
    for (size_t i = (size_t)w * (size_t)h; i > 0; i--, from += 4) {
        int opacity = from[3];
        for (int c = 0; c < 3; c++)
            *to++ = (unsigned char)((from[c] * opacity + 255 * (255 - opacity) + 127) / 255);
    }
}

static unsigned char *load_webp(const unsigned char *file, size_t size, int *w, int *h)
{
    WebPBitstreamFeatures info;
    if (WebPGetFeatures(file, size, &info) != VP8_STATUS_OK || !fits(info.width, info.height))
        return NULL;
    // Not WebPDecodeRGB, because what it returns has to go to WebPFree.
    int channels = info.has_alpha ? 4 : 3, stride = info.width * channels;
    size_t bytes = (size_t)stride * (size_t)info.height;
    unsigned char *pixels = malloc(bytes);
    if (!pixels)
        return NULL;
    if (!(info.has_alpha ? WebPDecodeRGBAInto : WebPDecodeRGBInto)(file, size, pixels, bytes,
                                                                  stride)) {
        free(pixels);
        return NULL;
    }
    if (info.has_alpha)
        flatten(pixels, info.width, info.height);
    *w = info.width;
    *h = info.height;
    return pixels;
}

static unsigned char *load_other(const unsigned char *file, size_t size, int *w, int *h)
{
    int channels;
    if (!stbi_info_from_memory(file, (int)size, w, h, &channels) || !fits(*w, *h))
        return NULL;
    bool has_alpha = channels == 2 || channels == 4;
    if (!has_alpha)
        return stbi_load_from_memory(file, (int)size, w, h, &channels, 3);
    unsigned char *pixels = stbi_load_from_memory(file, (int)size, w, h, &channels, 4);
    if (pixels)
        flatten(pixels, *w, *h);
    return pixels;
}

unsigned char *picture_decode(const unsigned char *file, size_t size, int *width, int *height)
{
    // By content, because files from the web often have the wrong extension.
    if (size >= 12 && memcmp(file, "RIFF", 4) == 0 && memcmp(file + 8, "WEBP", 4) == 0)
        return load_webp(file, size, width, height);
    return size <= MAX_FILE ? load_other(file, size, width, height) : NULL;
}

// Frees the file, which may be NULL.
static unsigned char *decode_file(unsigned char *file, size_t size, int *width, int *height)
{
    unsigned char *pixels = file ? picture_decode(file, size, width, height) : NULL;
    free(file);
    return pixels;
}

unsigned char *picture_load(const char *path, int *width, int *height)
{
    size_t size = 0;
    unsigned char *file = fs_read(path, MAX_FILE, &size);
    return decode_file(file, size, width, height);
}

unsigned char *picture_load_zipped(const char *path, const char *name, int *width, int *height)
{
    size_t size = 0;
    unsigned char *file = zip_read(path, name, MAX_FILE, &size);
    return decode_file(file, size, width, height);
}
