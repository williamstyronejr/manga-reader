// Draws a DrawList into memory. Used for the first frame, while the GPU driver
// is still loading, and on machines without a usable GPU driver.
#ifndef RENDER_CPU_H
#define RENDER_CPU_H

#include "draw.h"

// pixels: 0x00RRGGBB, stride in pixels.
void cpu_render(const DrawList *list, uint32_t *pixels, int stride);

#endif
