// The fonts of the system, for letters that the built-in one lacks.
#ifndef SYSTEM_FONT_H
#define SYSTEM_FONT_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    const unsigned char *data; // stays there for good
    int index;                 // of the font, in a file with several
} SystemFont;

// A font that may have this letter; `attempt` counts up from 0 for as long as it does
// not. Returns false if there are no more. Slow, and only for one thread at a time.
bool system_font(uint32_t letter, int attempt, SystemFont *font);

#endif
