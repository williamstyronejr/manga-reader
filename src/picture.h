// Decodes picture files. Slow; safe to call from any thread.
#ifndef PICTURE_H
#define PICTURE_H

#include <stdbool.h>

bool picture_is_supported(const char *name); // by extension

// Rows of red, green, blue bytes from the top (malloc'ed), or NULL.
unsigned char *picture_load(const char *path, int *width, int *height);

#endif
