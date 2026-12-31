#include "cover.h"
#include "fs.h"
#include "picture.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STBI_WRITE_NO_STDIO
#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include <stb_image_write.h>
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

// Cuts the picture to the shape of a cover and averages it down to size.
static void shrink(const uint32_t *source, int w, int h, uint32_t *out, int out_w, int out_h)
{
    int crop_w = w, crop_h = h;
    if ((int64_t)w * out_h > (int64_t)h * out_w)
        crop_w = (int)((int64_t)h * out_w / out_h);
    else
        crop_h = (int)((int64_t)w * out_h / out_w);
    crop_w = crop_w < 1 ? 1 : crop_w;
    crop_h = crop_h < 1 ? 1 : crop_h;
    int left = (w - crop_w) / 2; // tall strips keep their top, where the title is

    for (int y = 0; y < out_h; y++) {
        int y0 = (int)((int64_t)y * crop_h / out_h);
        int y1 = (int)((int64_t)(y + 1) * crop_h / out_h);
        y1 = y1 > y0 ? y1 : y0 + 1;
        for (int x = 0; x < out_w; x++) {
            int x0 = left + (int)((int64_t)x * crop_w / out_w);
            int x1 = left + (int)((int64_t)(x + 1) * crop_w / out_w);
            x1 = x1 > x0 ? x1 : x0 + 1;
            uint64_t red = 0, green = 0, blue = 0;
            for (int sy = y0; sy < y1; sy++) {
                const uint32_t *row = source + (size_t)sy * (size_t)w;
                for (int sx = x0; sx < x1; sx++) {
                    red += row[sx] >> 16 & 255;
                    green += row[sx] >> 8 & 255;
                    blue += row[sx] & 255;
                }
            }
            uint64_t n = (uint64_t)(y1 - y0) * (uint64_t)(x1 - x0);
            *out++ = (uint32_t)((red + n / 2) / n << 16 | (green + n / 2) / n << 8 |
                                (blue + n / 2) / n);
        }
    }
}

typedef struct {
    unsigned char *data;
    size_t size, capacity;
} Buffer;

static void append(void *context, void *data, int size)
{
    Buffer *b = context;
    size_t need = b->size + (size_t)size;
    if (need > b->capacity) {
        size_t capacity = need * 2 > 65536 ? need * 2 : 65536;
        unsigned char *grown = realloc(b->data, capacity);
        if (!grown)
            return;
        b->data = grown;
        b->capacity = capacity;
    }
    memcpy(b->data + b->size, data, (size_t)size);
    b->size = need;
}

uint64_t cover_id(const char *path)
{
    uint64_t size, modified;
    if (!fs_stat(path, &size, &modified))
        return 0;
    uint64_t hash = 14695981039346656037u; // FNV-1a
    for (const char *p = path; *p; p++)
        hash = (hash ^ (unsigned char)*p) * 1099511628211u;
    hash = (hash ^ size) * 1099511628211u;
    return (hash ^ modified) * 1099511628211u;
}

static char *cache_path(uint64_t id, const char *cache_dir)
{
    if (!cache_dir || !id)
        return NULL;
    char name[40];
    snprintf(name, sizeof name, "%016llx.jpg", (unsigned long long)id);
    return fs_join(cache_dir, name);
}

static void write_cache(const char *path, const uint32_t *pixels)
{
    unsigned char *rgb = malloc(COVER_W * COVER_H * 3);
    for (int i = 0; rgb && i < COVER_W * COVER_H; i++)
        for (int c = 0; c < 3; c++)
            rgb[i * 3 + c] = (unsigned char)(pixels[i] >> (16 - 8 * c));
    Buffer jpeg = {0};
    if (rgb && stbi_write_jpg_to_func(append, &jpeg, COVER_W, COVER_H, 3, rgb, 90))
        fs_write(path, jpeg.data, jpeg.size);
    free(jpeg.data);
    free(rgb);
}

// As long as half of it has enough detail. What is cut off does not count.
static bool is_too_large(int w, int h)
{
    return w / 2 >= COVER_W && h / 2 >= COVER_H;
}

// Frees the picture.
static uint32_t *make_cover(Picture *picture, int width, int height)
{
    uint32_t *pixels = malloc((size_t)width * (size_t)height * sizeof *pixels);
    if (pixels)
        shrink(picture->parts[0], picture->width, picture->height, pixels, width, height);
    picture_free(picture);
    return pixels;
}

uint32_t *cover_load(const char *path, const char *inside, uint64_t id, const char *cache_dir)
{
    char *cached = cache_path(id, cache_dir);
    uint32_t *pixels = NULL;
    Picture picture;
    if (cached && picture_load(cached, (PictureWish){0}, &picture)) {
        if (picture.width == COVER_W && picture.height == COVER_H) {
            pixels = picture.parts[0];
            picture.part_count = 0; // now ours
        }
        picture_free(&picture);
    }
    PictureWish wish = {.is_too_large = is_too_large};
    if (!pixels && (inside ? picture_load_zipped(path, inside, wish, &picture)
                           : picture_load(path, wish, &picture))) {
        pixels = make_cover(&picture, COVER_W, COVER_H);
        if (pixels && cached)
            write_cache(cached, pixels);
    }
    free(cached);
    return pixels;
}

uint32_t *cover_decode(const unsigned char *file, size_t size, int width, int height)
{
    Picture picture;
    return picture_decode(file, size, (PictureWish){0}, &picture)
               ? make_cover(&picture, width, height) : NULL;
}
