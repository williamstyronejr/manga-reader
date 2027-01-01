// Turns picture files into cover thumbnails of one fixed size.
#ifndef COVER_HEADER
#define COVER_HEADER

#include <stddef.h>
#include <stdint.h>

enum { COVER_W = 384, COVER_H = 576 };

// Tells picture files apart. Changes whenever the file does; 0 if there is none.
uint64_t cover_id(const char *path);

// COVER_W x COVER_H pixels as in picture.h (malloc'ed), or NULL. Remembers the result
// in cache_dir (may be NULL) under the id of the file. If that is a ZIP file, `inside` is
// the name of the picture in it, otherwise NULL. Slow; safe to call from any thread.
uint32_t *cover_load(const char *path, const char *inside, uint64_t id, const char *cache_dir);

// The same from a file in memory, in any size.
uint32_t *cover_decode(const unsigned char *file, size_t size, int width, int height);

// Cuts a picture to another shape and averages it down to that size.
void cover_shrink(const uint32_t *source, int w, int h, uint32_t *out, int out_w, int out_h);

#endif
