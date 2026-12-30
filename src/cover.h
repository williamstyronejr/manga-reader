// Turns picture files into cover thumbnails of one fixed size.
#ifndef COVER_HEADER
#define COVER_HEADER

#include <stddef.h>
#include <stdint.h>

enum { COVER_W = 384, COVER_H = 576 };

// COVER_W x COVER_H pixels (0x00RRGGBB, malloc'ed), or NULL. Remembers the result
// in cache_dir (may be NULL). Slow; safe to call from any thread.
uint32_t *cover_load(const char *path, const char *cache_dir);

// The same from a file in memory, in any size.
uint32_t *cover_decode(const unsigned char *file, size_t size, int width, int height);

#endif
