// Text, drawn with the built-in font. Main thread only.
#ifndef TEXT_H
#define TEXT_H

#include "draw.h"

// Sizes and positions are in physical pixels; y is the baseline.
float text_width(const char *utf8, float size);
// Shortens the text with "..." if it is wider than max_width (0: no limit).
void text_draw(DrawList *list, const char *utf8, float x, float y, float size, uint32_t color,
               float max_width);

#endif
