// Draws one screen into a picture file, without a window. For whoever changes the theme and
// wants to see it, above all programs, which cannot look at the window.
#ifndef SCREENSHOT_H
#define SCREENSHOT_H

#include <stdbool.h>

// `screen` is one of config_screens. Changes nothing of what the app remembers. Returns
// false, and says why, if it cannot be done.
bool screenshot(const char *file, const char *screen, int width, int height, const char *library);

#endif
