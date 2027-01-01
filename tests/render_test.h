// What render_test.c needs to know about a renderer to compare it with the one for the CPU.
// Each is in a file of its own, and CMake picks the one that the system uses.
#ifndef RENDER_TEST_H
#define RENDER_TEST_H

#include <stdbool.h>
#include <stdint.h>

#include "../src/draw.h"

typedef struct {
    const char *name;
    // Gets ready to draw at this size, not on the screen. Returns false if that is not possible
    // on this machine.
    bool (*open)(int width, int height);
    bool (*render)(const DrawList *list); // as gl_render
    // As metal_render_part, or NULL if it has none.
    bool (*render_part)(const DrawList *list, int x, int y, int w, int h, uint32_t *pixels);
    // Everything that render has drawn: 0xRRGGBB, whatever is above that, from the top down.
    // Returns false if there was an error since the last time.
    bool (*read)(uint32_t *pixels);
    void (*close)(void);
} TestRenderer;

extern const TestRenderer test_renderer;

#endif
