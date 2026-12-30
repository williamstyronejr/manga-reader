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
static void shrink(const unsigned char *source, int w, int h, unsigned char *out)
{
    int crop_w = w, crop_h = h;
    if ((int64_t)w * COVER_H > (int64_t)h * COVER_W)
        crop_w = (int)((int64_t)h * COVER_W / COVER_H);
    else
        crop_h = (int)((int64_t)w * COVER_H / COVER_W);
    crop_w = crop_w < 1 ? 1 : crop_w;
    crop_h = crop_h < 1 ? 1 : crop_h;
    int left = (w - crop_w) / 2; // tall strips keep their top, where the title is

    for (int y = 0; y < COVER_H; y++) {
        int y0 = (int)((int64_t)y * crop_h / COVER_H);
        int y1 = (int)((int64_t)(y + 1) * crop_h / COVER_H);
        y1 = y1 > y0 ? y1 : y0 + 1;
        for (int x = 0; x < COVER_W; x++) {
            int x0 = left + (int)((int64_t)x * crop_w / COVER_W);
            int x1 = left + (int)((int64_t)(x + 1) * crop_w / COVER_W);
            x1 = x1 > x0 ? x1 : x0 + 1;
            uint64_t sum[3] = {0};
            for (int sy = y0; sy < y1; sy++) {
                const unsigned char *p = source + ((size_t)sy * (size_t)w + (size_t)x0) * 3;
                for (int sx = x0; sx < x1; sx++, p += 3) {
                    sum[0] += p[0];
                    sum[1] += p[1];
                    sum[2] += p[2];
                }
            }
            uint64_t n = (uint64_t)(y1 - y0) * (uint64_t)(x1 - x0);
            for (int c = 0; c < 3; c++)
                *out++ = (unsigned char)((sum[c] + n / 2) / n);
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

// Changes whenever the file does, so old thumbnails are never shown.
static char *cache_path(const char *path, const char *cache_dir)
{
    uint64_t size, modified;
    if (!cache_dir || !fs_stat(path, &size, &modified))
        return NULL;
    uint64_t hash = 14695981039346656037u; // FNV-1a
    for (const char *p = path; *p; p++)
        hash = (hash ^ (unsigned char)*p) * 1099511628211u;
    hash = (hash ^ size) * 1099511628211u;
    hash = (hash ^ modified) * 1099511628211u;
    char name[40];
    snprintf(name, sizeof name, "%016llx.jpg", (unsigned long long)hash);
    return fs_join(cache_dir, name);
}

uint32_t *cover_load(const char *path, const char *cache_dir)
{
    char *cached = cache_path(path, cache_dir);
    int w = 0, h = 0;
    unsigned char *rgb = cached ? picture_load(cached, &w, &h) : NULL;
    if (rgb && (w != COVER_W || h != COVER_H)) {
        free(rgb);
        rgb = NULL;
    }

    unsigned char *full = rgb ? NULL : picture_load(path, &w, &h);
    if (full) {
        rgb = malloc(COVER_W * COVER_H * 3);
        if (rgb) {
            shrink(full, w, h, rgb);
            Buffer jpeg = {0};
            if (cached && stbi_write_jpg_to_func(append, &jpeg, COVER_W, COVER_H, 3, rgb, 90))
                fs_write(cached, jpeg.data, jpeg.size);
            free(jpeg.data);
        }
        free(full);
    }
    free(cached);

    uint32_t *pixels = rgb ? malloc(COVER_W * COVER_H * sizeof *pixels) : NULL;
    for (int i = 0; pixels && i < COVER_W * COVER_H; i++)
        pixels[i] = (uint32_t)rgb[i * 3] << 16 | (uint32_t)rgb[i * 3 + 1] << 8 | rgb[i * 3 + 2];
    free(rgb);
    return pixels;
}
