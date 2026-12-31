// What the app wants on screen, described without saying how it gets there.
// Renderers (render_gl.c, render_cpu.c) must produce the same picture from it.
#ifndef DRAW_H
#define DRAW_H

#include <stdint.h>

// A picture. Belongs to the app; all of this is for the main thread only.
typedef struct {
    int width, height;
    uint32_t *pixels; // 0xRRGGBB, whatever is above that; NULL once the GPU has its own copy
    uint32_t texture; // renderer's copy, 0 if there is none
} Image;

void image_free(Image *image);
// For renderers: the next texture that nobody uses any more, or 0.
uint32_t image_next_dead_texture(void);

// Letters drawn so far, packed into one square picture of 8-bit coverage.
typedef struct {
    uint8_t *pixels;
    int size;
    int dirty_top, dirty_bottom; // rows changed since the renderer last looked
} GlyphAtlas;

typedef enum { QUAD_SOLID, QUAD_IMAGE, QUAD_GLYPH } QuadKind;

// A rounded rectangle in physical pixels, origin top left. Filled with a color,
// a picture (color gives only the opacity), or a letter from the atlas.
typedef struct {
    float x, y, w, h;
    float radius;
    uint32_t color; // 0xAARRGGBB
    int32_t kind;
    float u, v; // letters: position in the atlas; w and h are the same there
    Image *image;
} Quad;

enum { MAX_UPCOMING = 32 };

typedef struct {
    int width, height;   // window size in physical pixels
    float scale;         // physical pixels per logical unit (2.0 on a 2x display)
    uint32_t background; // 0xRRGGBB, whatever is above that
    Quad *quads;         // drawn in order, later ones on top
    int count, capacity;
    GlyphAtlas *glyphs; // set if there are letters
    Image *upcoming[MAX_UPCOMING]; // see draw_prepare
    int upcoming_count;
} DrawList;

void draw_quad(DrawList *list, Quad quad);
// The picture is not on screen but soon may be: a good time to give the GPU its
// copy is when there is nothing else to do.
void draw_prepare(DrawList *list, Image *image);
void draw_list_free(DrawList *list);

#endif
