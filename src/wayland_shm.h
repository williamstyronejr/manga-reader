// CPU-drawn frames on a Wayland surface, through shared memory buffers.
#ifndef WAYLAND_SHM_H
#define WAYLAND_SHM_H

#include <stdbool.h>
#include <stdint.h>

struct wl_display;
struct wl_shm;
struct wl_surface;

// shm stays owned by the caller and must outlive the module.
bool shm_init(struct wl_display *display, struct wl_shm *shm, struct wl_surface *surface);
uint32_t *shm_acquire(int width, int height, int *stride); // NULL on failure
void shm_commit(void); // shows the buffer from the last shm_acquire()
void shm_shutdown(void); // what is on screen stays there

#endif
