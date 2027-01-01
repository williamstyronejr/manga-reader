// What renderers for the GPU have in common: in which order things are drawn, which pictures
// are copied to the GPU and when, and where glass needs a copy of what is behind it. A
// renderer only says how each of these steps is done, so that all of them do the same.
#ifndef RENDER_GPU_H
#define RENDER_GPU_H

#include <stdbool.h>
#include <stdint.h>

#include "draw.h"

typedef struct {
    // Takes the letters. All of them if the atlas has another size than before, otherwise only
    // the rows that have changed, if there are any.
    void (*take_glyphs)(const GlyphAtlas *atlas);
    // Copies a picture to the GPU, with mipmaps. Returns any number but 0 to know it by, or 0
    // if that failed.
    uint32_t (*new_texture)(const Image *image);
    void (*free_texture)(uint32_t texture);
    // Draws some of the shapes in the list, all with the same picture. 0: none of them has one.
    void (*draw_quads)(int first, int count, uint32_t texture);
    // Keeps what has been drawn so far, at half the size and with mipmaps, for the glass that
    // comes next.
    void (*copy_behind)(const DrawList *list);
} GpuSteps;

// Does all of the above for a list. Before this, the renderer clears the window and hands the
// shapes to the GPU. Returns false if some pictures had to wait, so that scrolling stays
// smooth, and another frame should follow.
bool gpu_draw(const GpuSteps *steps, const DrawList *list);

typedef struct {
    float cell;  // size of the squares that are averaged, in pixels
    float level; // the mipmap of the copy that has them
    float edge;  // width of the lens, in pixels
    float line;  // width of the line around it, in pixels
} GlassSize;

GlassSize gpu_glass_size(float scale);

#endif
