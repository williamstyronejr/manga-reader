#include "glass_layers.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static bool same_quad(const Quad *a, const Quad *b) // memcmp would look between the fields too
{
    return a->x == b->x && a->y == b->y && a->w == b->w && a->h == b->h &&
           a->radius == b->radius && a->color == b->color && a->kind == b->kind && a->u == b->u &&
           a->v == b->v && a->image == b->image;
}

// Only the part of the window where there is something has to be drawn.
static void find_place(GlassLayer *layer)
{
    const DrawList *list = &layer->on_top;
    float left = (float)list->width, top = (float)list->height, right = 0, bottom = 0;
    for (int i = 0; i < list->count; i++) {
        const Quad *q = &list->quads[i];
        if (q->color >> 24 == 0)
            continue;
        left = fminf(left, q->x - 1); // smooth edges
        top = fminf(top, q->y - 1);
        right = fmaxf(right, q->x + q->w + 1);
        bottom = fmaxf(bottom, q->y + q->h + 1);
    }
    layer->x = (int)floorf(fmaxf(left, 0));
    layer->y = (int)floorf(fmaxf(top, 0));
    layer->w = (int)ceilf(fminf(right, (float)list->width)) - layer->x;
    layer->h = (int)ceilf(fminf(bottom, (float)list->height)) - layer->y;
    if (layer->w <= 0 || layer->h <= 0)
        layer->x = layer->y = layer->w = layer->h = 0;
}

static bool compare(GlassLayers *g, int index)
{
    const GlassLayer *layer = &g->layers[index];
    const DrawList *list = &layer->on_top;
    if (g->last[index].count != list->count || g->last[index].x != layer->x ||
        g->last[index].y != layer->y || g->last[index].w != layer->w ||
        g->last[index].h != layer->h)
        return false;
    for (int i = 0; i < list->count; i++) // pictures may still be on their way
        if (list->quads[i].kind == QUAD_IMAGE ||
            !same_quad(&list->quads[i], &g->last[index].quads[i]))
            return false;
    return true;
}

static void remember(GlassLayers *g, int index)
{
    const GlassLayer *layer = &g->layers[index];
    int count = layer->on_top.count;
    if (count > g->last[index].capacity) {
        Quad *grown = realloc(g->last[index].quads, (size_t)count * sizeof *grown);
        if (!grown) {
            g->last[index].count = -1;
            return;
        }
        g->last[index].quads = grown;
        g->last[index].capacity = count;
    }
    if (count)
        memcpy(g->last[index].quads, layer->on_top.quads, (size_t)count * sizeof(Quad));
    g->last[index].count = count;
    g->last[index].x = layer->x;
    g->last[index].y = layer->y;
    g->last[index].w = layer->w;
    g->last[index].h = layer->h;
}

bool glass_split(GlassLayers *g, const DrawList *list)
{
    // Once the atlas has been emptied, the same place in it can have another letter.
    const GlyphAtlas *atlas = list->glyphs;
    if (atlas && atlas->dirty_top == 0 && atlas->dirty_bottom == atlas->size)
        glass_forget(g);

    DrawList below = *list; // keeps the memory that it had
    below.quads = g->below.quads;
    below.capacity = g->below.capacity;
    below.count = 0;
    int before = g->count;
    g->below = below;
    g->count = 0;
    for (int i = 0; i < list->count; i++) {
        const Quad *q = &list->quads[i];
        if (q->kind == QUAD_GLASS) {
            if (g->count == MAX_GLASS_LAYERS) {
                glass_forget(g);
                return false;
            }
            GlassLayer *layer = &g->layers[g->count++];
            *layer = (GlassLayer){.glass = *q, .on_top = *list};
            layer->on_top.quads = &list->quads[i + 1];
            layer->on_top.count = layer->on_top.capacity = layer->on_top.upcoming_count = 0;
        } else if (g->count) {
            g->layers[g->count - 1].on_top.count++;
        } else {
            draw_quad(&g->below, *q);
        }
    }
    // The glass of a system shows what is behind it. If that is nothing, there has to be
    // something: our own glass without a color of its own.
    for (int i = 0; i < g->count; i++) {
        Quad reflection = g->layers[i].glass;
        reflection.color &= 0xFFFFFF;
        if (reflection.u != 0)
            draw_quad(&g->below, reflection);
    }
    for (int i = 0; i < g->count; i++) {
        find_place(&g->layers[i]);
        g->layers[i].same = i < before && compare(g, i);
        remember(g, i);
    }
    return true;
}

void glass_forget(GlassLayers *g)
{
    g->count = 0;
    for (int i = 0; i < MAX_GLASS_LAYERS; i++)
        g->last[i].count = -1;
}

void glass_layers_free(GlassLayers *g)
{
    draw_list_free(&g->below);
    for (int i = 0; i < MAX_GLASS_LAYERS; i++)
        free(g->last[i].quads);
    *g = (GlassLayers){0};
}
