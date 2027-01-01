// Puts pixels drawn by the CPU into the window: used when there is no usable GPU driver,
// and on Windows also until it is loaded. One implementation per OS family.
#ifndef PRESENT_H
#define PRESENT_H

#include <stdbool.h>
#include <stdint.h>

// A window as the system knows it.
typedef struct {
    void *window;      // HWND, NSView * (the content of the window) or struct wl_surface *
    void *display;     // Linux: struct wl_display *, or the Display * of X11
    unsigned long x11; // Linux: the Window of X11; 0 means that this is Wayland
} NativeWindow;

// The window must exist for as long as this is in use.
bool present_init(NativeWindow window);
// Returns a buffer of at least width x height pixels, or NULL on failure.
uint32_t *present_acquire(int width, int height, int *stride);
// Shows the buffer from the last present_acquire(), which had this size.
void present_commit(int width, int height);
void present_shutdown(void);

#endif
