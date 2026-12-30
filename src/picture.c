#include "picture.h"
#include "fs.h"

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

enum { MAX_FILE = 64 << 20, MAX_PIXELS = 64 << 20 };

bool picture_is_supported(const char *name)
{
    static const char *const extensions[] = {".jpg", ".jpeg", ".png", ".bmp", ".gif"};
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

unsigned char *picture_load(const char *path, int *width, int *height)
{
    size_t size = 0;
    int w, h, channels;
    unsigned char *rgb = NULL, *file = fs_read(path, MAX_FILE, &size);
    if (file && stbi_info_from_memory(file, (int)size, &w, &h, &channels) && w > 0 && h > 0 &&
        w <= MAX_PIXELS / h)
        rgb = stbi_load_from_memory(file, (int)size, width, height, &channels, 3);
    free(file);
    return rgb;
}
