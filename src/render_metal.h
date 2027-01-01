// Draws a DrawList with Metal, for macOS. The objects of Metal are `id`s of Objective-C.
#ifndef RENDER_METAL_H
#define RENDER_METAL_H

#include <stdbool.h>

#include <objc/objc.h>

#include "draw.h"

enum { METAL_PIXELS = 80 }; // MTLPixelFormatBGRA8Unorm, which everything is drawn to

// Loads the driver and compiles the shaders. Needs no window: safe to call on a loading thread,
// as long as only the drawing thread calls anything below. Returns false if this Mac has no
// Metal; then nothing is left behind.
bool metal_init(void);
id metal_device(void); // an MTLDevice; still belongs to the renderer

// Describes the frame to the GPU, which starts with it at metal_finish. New pictures are copied
// there, a few per frame so that scrolling stays smooth. target: an MTLTexture of the size of
// the list, which shaders can read as well. Returns false if some pictures had to wait and
// another frame should follow.
bool metal_render(const DrawList *list, id target);
// drawable: the MTLDrawable with the target, to be shown as soon as it is done, or NULL.
// with_views: it shows together with what else changes in the current CATransaction. The layer
// must be set to do that.
void metal_finish(id drawable, bool with_views);

// The same into memory, without a background, and only the part of the window that begins at
// x, y. Waits for it. Not between the two above. The list must not have glass. pixels: w * h,
// 0xAARRGGBB, with the colors multiplied by the opacity.
bool metal_render_part(const DrawList *list, int x, int y, int w, int h, uint32_t *pixels);

// Copies the upper left part of a texture, once everything before this is drawn. Returns false
// if the GPU could not do that.
bool metal_read(id texture, int w, int h, uint32_t *pixels);

void metal_shutdown(void); // does nothing if there was no metal_init

#endif
