#include "draw.h"

#include <stdlib.h>

void draw_rect(DrawList *list, Quad quad)
{
    if (quad.w <= 0 || quad.h <= 0)
        return;
    if (list->count == list->capacity) {
        int capacity = list->capacity ? list->capacity * 2 : 256;
        Quad *quads = realloc(list->quads, (size_t)capacity * sizeof *quads);
        if (!quads)
            return; // out of memory: skip the shape rather than crash
        list->quads = quads;
        list->capacity = capacity;
    }
    float limit = (quad.w < quad.h ? quad.w : quad.h) / 2;
    if (quad.radius > limit)
        quad.radius = limit;
    list->quads[list->count++] = quad;
}

void draw_list_free(DrawList *list)
{
    free(list->quads);
    *list = (DrawList){0};
}
