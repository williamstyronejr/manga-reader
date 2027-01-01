#include "draw.h"

#include <stdlib.h>

static uint32_t *dead;
static int dead_count, dead_capacity;

void image_free(Image *image)
{
    if (image->texture) {
        if (dead_count == dead_capacity) {
            int capacity = dead_capacity ? dead_capacity * 2 : 64;
            uint32_t *grown = realloc(dead, (size_t)capacity * sizeof *grown);
            if (grown) {
                dead = grown;
                dead_capacity = capacity;
            }
        }
        if (dead_count < dead_capacity)
            dead[dead_count++] = image->texture;
    }
    free(image->pixels);
    *image = (Image){0};
}

uint32_t image_next_dead_texture(void)
{
    return dead_count ? dead[--dead_count] : 0;
}

bool image_has_dead_texture(void)
{
    return dead_count > 0;
}

bool draw_same_quad(const Quad *a, const Quad *b) // memcmp would look between the fields too
{
    return a->x == b->x && a->y == b->y && a->w == b->w && a->h == b->h &&
           a->radius == b->radius && a->color == b->color && a->kind == b->kind && a->u == b->u &&
           a->v == b->v && a->image == b->image;
}

void draw_quad(DrawList *list, Quad quad)
{
    if (quad.w <= 0 || quad.h <= 0 || quad.x > (float)list->width || quad.x + quad.w < 0 ||
        quad.y > (float)list->height || quad.y + quad.h < 0)
        return;
    if (list->count == list->capacity) {
        int capacity = list->capacity ? list->capacity * 2 : 1024;
        Quad *quads = realloc(list->quads, (size_t)capacity * sizeof *quads);
        if (!quads)
            return; // out of memory: skip the shape rather than crash
        list->quads = quads;
        list->capacity = capacity;
    }
    float limit = (quad.w < quad.h ? quad.w : quad.h) / 2;
    if (quad.radius > limit)
        quad.radius = limit;
    if (quad.radius < 0)
        quad.radius = 0;
    list->quads[list->count++] = quad;
}

int draw_glass_cell(float scale)
{
    int cell = 4;
    while ((float)cell * 1.5f < GLASS_BLUR * scale && cell < 64)
        cell *= 2;
    return cell;
}

void draw_prepare(DrawList *list, Image *image)
{
    if (image->pixels && list->upcoming_count < MAX_UPCOMING)
        list->upcoming[list->upcoming_count++] = image;
}

void draw_list_free(DrawList *list)
{
    free(list->quads);
    *list = (DrawList){0};
}
