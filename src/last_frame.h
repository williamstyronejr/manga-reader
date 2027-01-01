// Remembers what the window shows, so that a frame that would look the same need not be drawn:
// most events, such as those of the pointer, change nothing. For windows that are drawn by the
// GPU. They have to call last_frame_forget whenever the system wants a new frame, or has lost
// the old one.
#ifndef LAST_FRAME_H
#define LAST_FRAME_H

#include <stdbool.h>

#include "draw.h"

typedef struct {
    struct ShownQuad *quads;
    int count, capacity;
    bool known; // there is a frame to compare with
    int width, height;
    float scale;
    uint32_t background;
    SystemGlass system_glass;
    float system_tint;
} LastFrame;

// Is this what the window shows, with nothing left to do for the renderer either?
bool last_frame_is(const LastFrame *last, const DrawList *list);
// Call this after the frame was drawn completely.
void last_frame_set(LastFrame *last, const DrawList *list);
void last_frame_forget(LastFrame *last);
void last_frame_free(LastFrame *last);

#endif
