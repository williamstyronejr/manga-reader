// Decodes picture files. Slow; safe to call from any thread.
#ifndef PICTURE_H
#define PICTURE_H

#include <stdbool.h>
#include <stddef.h>

bool picture_is_supported(const char *name); // by extension
bool picture_is_cover(const char *name);     // a picture called "cover"
// The usual extension for the contents of a file, without the dot; NULL if it is
// not a picture that can be shown.
const char *picture_type(const unsigned char *file, size_t size);

// Rows of red, green, blue bytes from the top (malloc'ed), or NULL.
unsigned char *picture_load(const char *path, int *width, int *height);
// The same for one inside of a ZIP file.
unsigned char *picture_load_zipped(const char *path, const char *name, int *width, int *height);
unsigned char *picture_decode(const unsigned char *file, size_t size, int *width, int *height);

#endif
