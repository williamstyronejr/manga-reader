#include "render_gpu.h"

#include <math.h>
#include <stdlib.h>

enum { UPLOADS_PER_FRAME = 4 };

static bool upload(const GpuSteps *steps, Image *image)
{
    image->texture = steps->new_texture(image);
    if (!image->texture)
        return false; // tried again with the next frame, but that is no reason to draw one
    free(image->pixels);
    image->pixels = NULL;
    return true;
}

bool gpu_draw(const GpuSteps *steps, const DrawList *list)
{
    static bool started;
    for (uint32_t texture; (texture = image_next_dead_texture());)
        steps->free_texture(texture);

    if (list->glyphs) {
        steps->take_glyphs(list->glyphs);
        list->glyphs->dirty_top = list->glyphs->dirty_bottom = 0;
    }
    // The first frame may replace one drawn by the CPU, so it must be complete.
    int budget = started ? UPLOADS_PER_FRAME : list->count;
    const int all = budget;
    started = true;

    // Only another picture, or glass, needs a new draw call.
    bool complete = true;
    uint32_t bound = 0;
    int start = 0; // first shape that is not drawn yet
    for (int i = 0; i <= list->count; i++) {
        const Quad *q = i < list->count ? &list->quads[i] : NULL;
        Image *image = q && q->kind == QUAD_IMAGE ? q->image : NULL;
        bool glass = q && q->kind == QUAD_GLASS;
        if (q && !glass && (!image || (bound && image->texture == bound)))
            continue;
        if (i > start)
            steps->draw_quads(start, i - start, bound);
        start = i;
        if (glass)
            steps->copy_behind(list);
        if (!image)
            continue;
        if (!image->texture && image->pixels) {
            if (budget > 0) {
                upload(steps, image);
                budget--;
            } else {
                complete = false;
            }
        }
        if (image->texture)
            bound = image->texture;
        else
            start = i + 1; // leave it out for now
    }
    // One at a time, so that an animation in progress stays smooth.
    for (int i = 0; i < list->upcoming_count; i++) {
        Image *image = list->upcoming[i];
        if (image->texture || !image->pixels)
            continue;
        if (budget < all)
            return false;
        if (!upload(steps, image))
            break;
        budget--;
    }
    return complete;
}

GlassSize gpu_glass_size(float scale)
{
    int cell = draw_glass_cell(scale), level = -1; // the copy has half the size
    for (int size = cell; size > 1; size /= 2)
        level++;
    return (GlassSize){(float)cell, (float)level, GLASS_EDGE * scale,
                       fmaxf(GLASS_SHINE * scale, 1)};
}
