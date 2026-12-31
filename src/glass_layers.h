// Cuts a frame into layers, for systems that draw glass themselves: at the bottom what is
// below all glass, then each piece of glass with what lies on top of it. Knows nothing about
// the system, see glass_macos.c.
#ifndef GLASS_LAYERS_H
#define GLASS_LAYERS_H

#include <stdbool.h>

#include "draw.h"

enum { MAX_GLASS_LAYERS = 8 };

typedef struct {
    Quad glass;
    DrawList on_top; // drawn after it, and before the next glass. Not to be freed
    int x, y, w, h;  // the part of the window that this covers, in pixels; may be empty
    bool same;       // it covers the same part as in the last frame, and looks the same
} GlassLayer;

typedef struct {
    DrawList below; // also has the reflections, see Quad.u
    GlassLayer layers[MAX_GLASS_LAYERS];
    int count;
    // The last frame, to compare with.
    struct {
        Quad *quads;
        int count, capacity; // count is -1 if there is nothing to compare with
        int x, y, w, h;
    } last[MAX_GLASS_LAYERS];
} GlassLayers;

// Call this before the frame is drawn. The result is good until the next call, and as long as
// the list. Returns false if there is too much glass, or no memory.
bool glass_split(GlassLayers *g, const DrawList *list);
// Makes the next frame differ from this one, for when that could not be drawn completely.
void glass_forget(GlassLayers *g);
void glass_layers_free(GlassLayers *g);

#endif
