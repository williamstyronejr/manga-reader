// Text, drawn with the built-in font. Main thread only.
#ifndef TEXT_H
#define TEXT_H

#include <stdbool.h>
#include <stddef.h>

#include "draw.h"

// Letters that the built-in font lacks come from the fonts of the system. Looking for
// one takes a moment; until then there is a gap, and after that a new frame.
void text_begin_frame(void); // before any text is drawn
void text_stop(void);

// Sizes and positions are in physical pixels; y is the baseline.
float text_width(const char *utf8, float size);
bool text_is_known(const char *utf8); // whether there are fonts for all of its letters
// How many bytes fit into this width. With `words` it ends after a word if it can,
// and at the end of a line; the next line then starts after the spaces.
size_t text_fit(const char *utf8, float size, float width, bool words);
// Shortens the text with "..." if it is wider than max_width (0: no limit).
void text_draw(DrawList *list, const char *utf8, float x, float y, float size, uint32_t color,
               float max_width);

#endif
