// Fingers on the touchpad of a Mac, for the window of GLFW.
#ifndef GESTURES_MACOS_H
#define GESTURES_MACOS_H

// Calls this whenever two fingers have moved apart or together, with the factor since the
// last time, while events are handled. view: the NSView that the window shows. There can be
// one window only.
void gestures_listen(void *view, void (*zoomed)(float factor));

#endif
