// Text, drawn with the built-in font. Main thread only.
#ifndef TEXT_H
#define TEXT_H

#include <stdbool.h>
#include <stddef.h>

#include "draw.h"

// Sizes and positions are in physical pixels; y is the baseline.
float text_width(const char *utf8, float size);
bool text_is_known(const char *utf8); // whether the font has all of its letters
// How many bytes fit into this width. With `words` it ends after a word if it can,
// and at the end of a line; the next line then starts after the spaces.
size_t text_fit(const char *utf8, float size, float width, bool words);
// Shortens the text with "..." if it is wider than max_width (0: no limit).
void text_draw(DrawList *list, const char *utf8, float x, float y, float size, uint32_t color,
               float max_width);

#endif
