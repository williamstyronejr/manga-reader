// The glass of macOS 26 and later. It is a view of the system, which shows what is behind it
// in the window. So the window gets, from back to front: the picture that the GPU draws, the
// first glass, a view with what is on top of that, the second glass, and so on.
#ifndef GLASS_MACOS_H
#define GLASS_MACOS_H

#include <stdbool.h>
#include <stdint.h>

#include "glass_layers.h"

bool glass_available(void); // does the system have it?

// For each frame: begin, then put every layer in order, and end. The views change all at once.
// content: the NSView that the window shows; width and height: its size in points.
bool glass_begin(void *content, int width, int height, const DrawList *list);
// pixels: what is on top, as from metal_render_part. NULL: it is the same as before, or empty.
void glass_put(int index, const GlassLayer *layer, const uint32_t *pixels);
void glass_end(int count);
void glass_hide(void); // for a frame without it

// An NSAppearance, dark or light, for what the system draws on top of this color, 0xRRGGBB.
void *glass_appearance(uint32_t color);

#endif
