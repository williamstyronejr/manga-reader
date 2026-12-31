// Turns what a finger does into events: tapping, scrolling, flicking. For the window
// backends. Positions are in physical pixels.
//
// - A tap is EVENT_CLICK and EVENT_RELEASE with `touch` set.
// - Resting in one place for a while and letting go is EVENT_POINTER, as if the mouse
//   had moved there: it shows what is only visible under the pointer.
// - Moving is EVENT_TOUCH when the finger is put down, then EVENT_SCROLL, then
//   EVENT_FLING when it is lifted.
//
// One finger counts at a time; others are ignored until it is lifted.
#ifndef TOUCH_H
#define TOUCH_H

#include "platform.h"

typedef void TouchSend(Event event);

void touch_down(TouchSend *send, int64_t finger, float x, float y, float scale);
void touch_move(TouchSend *send, int64_t finger, float x, float y);
void touch_up(TouchSend *send, int64_t finger);
void touch_cancel(TouchSend *send); // the system has taken the touch for itself

#endif
