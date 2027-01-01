// Puts pixels drawn by the CPU into the window, until the driver of the GPU is loaded or if
// there is none. For Windows and macOS; the windows of Linux do this themselves.
#ifndef PRESENT_H
#define PRESENT_H

#include <stdbool.h>
#include <stdint.h>

// window: a HWND, or the NSView * that is the content of the window. It must exist for as long
// as this is in use.
bool present_init(void *window);
// Returns a buffer of at least width x height pixels, or NULL on failure.
uint32_t *present_acquire(int width, int height, int *stride);
// Shows the buffer from the last present_acquire(), which had this size.
void present_commit(int width, int height);
void present_shutdown(void);

#endif
