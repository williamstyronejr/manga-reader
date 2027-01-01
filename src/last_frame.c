#include "last_frame.h"

#include <stdlib.h>

// The same Image can have another picture by now.
struct ShownQuad {
    Quad quad;
    uint32_t texture;
};

static uint32_t texture_of(const Quad *quad)
{
    return quad->kind == QUAD_IMAGE && quad->image ? quad->image->texture : 0;
}

static bool is_waiting(const Quad *quad) // for the GPU to get the picture
{
    return quad->kind == QUAD_IMAGE && quad->image && quad->image->pixels;
}

bool last_frame_is(const LastFrame *last, const DrawList *list)
{
    const GlyphAtlas *atlas = list->glyphs;
    if (!last->known || list->upcoming_count || image_has_dead_texture() ||
        (atlas && atlas->dirty_top < atlas->dirty_bottom))
        return false;
    if (last->count != list->count || last->width != list->width ||
        last->height != list->height || last->scale != list->scale ||
        last->background != list->background || last->system_glass != list->system_glass ||
        last->system_tint != list->system_tint)
        return false;
    for (int i = 0; i < list->count; i++) {
        const Quad *quad = &list->quads[i];
        if (is_waiting(quad) || !draw_same_quad(quad, &last->quads[i].quad) ||
            texture_of(quad) != last->quads[i].texture)
            return false;
    }
    return true;
}

void last_frame_set(LastFrame *last, const DrawList *list)
{
    last->known = false;
    if (list->count > last->capacity) {
        struct ShownQuad *grown = realloc(last->quads, (size_t)list->capacity * sizeof *grown);
        if (!grown)
            return;
        last->quads = grown;
        last->capacity = list->capacity;
    }
    for (int i = 0; i < list->count; i++)
        last->quads[i] = (struct ShownQuad){list->quads[i], texture_of(&list->quads[i])};
    last->count = list->count;
    last->width = list->width;
    last->height = list->height;
    last->scale = list->scale;
    last->background = list->background;
    last->system_glass = list->system_glass;
    last->system_tint = list->system_tint;
    last->known = true;
}

void last_frame_forget(LastFrame *last)
{
    last->known = false;
}

void last_frame_free(LastFrame *last)
{
    free(last->quads);
    *last = (LastFrame){0};
}
