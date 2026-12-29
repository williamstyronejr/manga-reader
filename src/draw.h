// What the app wants on screen, described without saying how it gets there.
// Renderers (render_gl.c, render_cpu.c) must produce the same picture from it.
#ifndef DRAW_H
#define DRAW_H

#include <stdint.h>

// A rounded rectangle in physical pixels, origin top left.
typedef struct {
    float x, y, w, h;
    float radius;
    uint32_t color; // 0xAARRGGBB
} Quad;

typedef struct {
    int width, height;   // window size in physical pixels
    float scale;         // physical pixels per logical unit (2.0 on a 2x display)
    uint32_t background; // 0x00RRGGBB
    Quad *quads;         // drawn in order, later ones on top
    int count, capacity;
} DrawList;

void draw_rect(DrawList *list, Quad quad);
void draw_list_free(DrawList *list);

#endif
