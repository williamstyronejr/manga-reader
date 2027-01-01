// OpenGL in the native windows of Linux, through EGL. The driver takes long to load, so another
// thread does that while the CPU draws. Everything else here is for the main thread.
#ifndef GPU_EGL_H
#define GPU_EGL_H

#include <stdbool.h>
#include <stdint.h>

#include <EGL/egl.h>

typedef enum { GPU_NONE, GPU_LOADING, GPU_LOADED, GPU_ACTIVE } GpuState;
GpuState gpu_state(void);

// platform: one of the EGL_PLATFORM_*. connect: returns the connection to the window system that
// is meant by that, or NULL; runs on the other thread. visual: what the window has, or 0 if that
// does not matter.
void gpu_start(EGLenum platform, void *(*connect)(void), EGLint visual);
int gpu_wait_fd(void); // something to read from here means that loading is over; or -1
// Collects the result, waiting for it if necessary. Tells the user if there is no OpenGL.
void gpu_finish_loading(void);
// Moves the window from CPU to GPU drawing, from GPU_LOADED to GPU_ACTIVE, or to GPU_NONE if that
// does not work. wait: whether gpu_swap waits for the screen, so that frames do not tear.
bool gpu_take_over(EGLNativeWindowType window, bool wait);
bool gpu_swap(void); // shows the frame
void gpu_get_size(int *width, int *height); // what the next frame will have
void gpu_shutdown(void); // before the window and the connection go

#endif
