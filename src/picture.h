// Decodes picture files. Slow; safe to call from any thread.
#ifndef PICTURE_H
#define PICTURE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

bool picture_is_supported(const char *name); // by extension
bool picture_is_cover(const char *name);     // a picture called "cover"
// The usual extension for the contents of a file, without the dot; NULL if it is
// not a picture that can be shown.
const char *picture_type(const unsigned char *file, size_t size);

typedef struct {
    int width, height;
    // From top to bottom, each of them malloc'ed. The pixels are 0xRRGGBB; what is in the
    // byte above that means nothing.
    uint32_t **parts;
    int part_count;
} Picture;

typedef struct {
    // Whether a picture of this size should be halved. Asked again until it is not. Many
    // JPEG files take much less time that way, because the details are never computed.
    // May be NULL.
    bool (*is_too_large)(int width, int height);
    int part_rows; // height of all parts but the last. 0: there is only one
} PictureWish;

// These return false if it cannot be shown. Free it with picture_free.
bool picture_load(const char *path, PictureWish wish, Picture *picture);
// The same for one inside of a ZIP file.
bool picture_load_zipped(const char *path, const char *name, PictureWish wish, Picture *picture);
bool picture_decode(const unsigned char *file, size_t size, PictureWish wish, Picture *picture);
void picture_free(Picture *picture);

#endif
