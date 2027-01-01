// Text and icons, drawn with the built-in fonts. Main thread only.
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

// The same in the font for titles and for what matters most, which is heavier.
float heading_width(const char *utf8, float size);
void heading_draw(DrawList *list, const char *utf8, float x, float y, float size, uint32_t color,
                  float max_width);

// Where they are in the font with the icons. For more of them, see the README.
typedef enum {
    ICON_NONE,
    ICON_LIBRARY = 0xE105,
    ICON_SEARCH = 0xE154,
    ICON_TAGS = 0xE35F,
    ICON_SETTINGS = 0xE299,
    ICON_BACK = 0xE04C,
    ICON_UP = 0xE04E,
    ICON_DOWN = 0xE046,
    ICON_OPEN = 0xE071, // a menu
    ICON_DELETE = 0xE18D,
    ICON_DOWNLOAD = 0xE0B6,
    ICON_CHECK = 0xE070,
    ICON_CLOSE = 0xE1B1,
    ICON_LINK = 0xE107,
    ICON_PLAY = 0xE13F,
    ICON_HELP = 0xE082,
    ICON_SHOWN = 0xE0BE,
    ICON_HIDDEN = 0xE0BF,
    ICON_SINGLE = 0xE37A,
    ICON_DUAL = 0xE09C,
    ICON_STRIP = 0xE4D5,
    ICON_FOLDER = 0xE0DC,
    ICON_ADD = 0xE140,
    ICON_TO_START = 0xE162, // of something else
    ICON_TO_END = 0xE163,
    ICON_LEFTWARD = 0xE493,
    ICON_RIGHTWARD = 0xE494,
} Icon;
// In a square of this size with the top left corner at x, y.
void icon_draw(DrawList *list, Icon icon, float x, float y, float size, uint32_t color);

#endif
