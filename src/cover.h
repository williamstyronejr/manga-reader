// Turns picture files into cover thumbnails of one fixed size.
#ifndef COVER_HEADER
#define COVER_HEADER

#include <stdbool.h>
#include <stdint.h>

enum { COVER_W = 384, COVER_H = 576 };

bool cover_is_picture(const char *name); // by extension, if we can decode it

// COVER_W x COVER_H pixels (0x00RRGGBB, malloc'ed), or NULL. Remembers the result
// in cache_dir (may be NULL). Slow; safe to call from any thread.
uint32_t *cover_load(const char *path, const char *cache_dir);

#endif
