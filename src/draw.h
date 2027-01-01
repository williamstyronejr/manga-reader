// What the app wants on screen, described without saying how it gets there.
// Renderers (render_*.c) must produce the same picture from it.
#ifndef DRAW_H
#define DRAW_H

#include <stdbool.h>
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
bool image_has_dead_texture(void); // whether there is one

// Letters drawn so far, packed into one square picture of 8-bit coverage.
typedef struct {
    uint8_t *pixels;
    int size;
    int dirty_top, dirty_bottom; // rows changed since the renderer last looked
} GlyphAtlas;

typedef enum { QUAD_SOLID, QUAD_IMAGE, QUAD_GLYPH, QUAD_GLASS } QuadKind;

// Glass shows what has been drawn before it, blurred, and as if through a lens at its edge.
// The color lies over that; its opacity is how much of what is behind it hides. These are
// for the renderers, in logical units:
#define GLASS_BLUR 22.0f  // to the next of the five points that count in each direction
#define GLASS_EDGE 9.0f   // width of the lens
#define GLASS_SHINE 1.4f  // width of the line around it

// A rounded rectangle in physical pixels, origin top left. Filled with a color,
// a picture (color gives only the opacity), a letter from the atlas, or glass.
typedef struct {
    float x, y, w, h;
    float radius;
    uint32_t color; // 0xAARRGGBB
    int32_t kind;
    // Letters: position in the atlas; w and h are the same there.
    // Glass: 1 to show what is next to its right edge, mirrored, instead of what is behind
    // it; -1 for the left edge; and the opacity of the whole.
    float u, v;
    Image *image;
} Quad;

enum { MAX_UPCOMING = 32 };

// Glass that the system draws, such as that of Apple.
typedef enum { SYSTEM_GLASS_NONE, SYSTEM_GLASS_REGULAR, SYSTEM_GLASS_CLEAR } SystemGlass;

typedef struct {
    int width, height;   // window size in physical pixels
    float scale;         // physical pixels per logical unit (2.0 on a 2x display)
    int title_bar;       // how much of the top lies below a title bar that shows it, as on macOS.
                         // Its buttons are on the left, and clicks are not for the app. Or 0
    bool full_bars;      // the sidebar fills the edge of the window, even if it is made of glass.
                         // Its corners would not go well with those of a window on macOS
    uint32_t background; // 0xRRGGBB, whatever is above that
    Quad *quads;         // drawn in order, later ones on top
    int count, capacity;
    GlyphAtlas *glyphs; // set if there are letters
    Image *upcoming[MAX_UPCOMING]; // see draw_prepare
    int upcoming_count;
    // Which glass the window should use for QUAD_GLASS if the system has it, and how much of
    // what is behind that its color hides, 0 to 1. Renderers do not look at this.
    SystemGlass system_glass;
    float system_tint;
} DrawList;

void draw_quad(DrawList *list, Quad quad);
bool draw_same_quad(const Quad *a, const Quad *b);
// The size of the squares, in pixels, that what is behind glass is averaged over before the
// blur. A power of two, so that it is a mipmap level.
int draw_glass_cell(float scale);
// The picture is not on screen but soon may be: a good time to give the GPU its
// copy is when there is nothing else to do.
void draw_prepare(DrawList *list, Image *image);
void draw_list_free(DrawList *list);

#endif
