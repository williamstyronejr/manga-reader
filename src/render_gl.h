// Draws a DrawList with OpenGL 3.3. The only file that knows about OpenGL; renderers for Metal
// or Direct3D would sit next to it. What they share is in render_gpu.h.
#ifndef RENDER_GL_H
#define RENDER_GL_H

#include <stdbool.h>

#include "draw.h"

typedef void (*GlFunction)(void);
typedef GlFunction (*GlLoader)(const char *name);

// Needs a current context, but not a window: safe to call on a loading thread
// as long as the context is then moved to the drawing thread.
bool gl_init(GlLoader load);
// Copies new pictures to the GPU, a few per frame so that scrolling stays smooth.
// Returns false if some had to wait and another frame should follow.
bool gl_render(const DrawList *list);
// The same into memory instead of the window, without a background, and only the part of the
// window that begins at x, y. The list must not have glass. pixels: w * h, 0xAARRGGBB, with
// the colors multiplied by the opacity.
bool gl_render_part(const DrawList *list, int x, int y, int w, int h, uint32_t *pixels);

#endif
