// CPU-drawn frames on Wayland surfaces, through shared memory buffers.
#ifndef WAYLAND_SHM_H
#define WAYLAND_SHM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct wl_buffer;
struct wl_display;
struct wl_event_queue;
struct wl_shm;
struct wl_shm_pool;
struct wl_surface;

// The frames of one surface. All of this is for wayland_shm.c only.
typedef struct {
    struct wl_display *display;
    struct wl_surface *surface;
    struct wl_event_queue *queue;
    struct wl_shm *shm;
    uint32_t format;
    // The compositor may keep reading a buffer after we commit it, so we rotate.
    struct ShmSlot {
        struct wl_shm_pool *pool;
        struct wl_buffer *buffer;
        uint32_t *pixels;
        size_t capacity; // bytes
        int width, height;
        bool busy;
    } slots[3], *current;
} ShmFrames;

// shm stays owned by the caller and must outlive the frames, which must not move. The pixels
// are 0xRRGGBB, or if they are `see_through` 0xAARRGGBB, with the colors multiplied by the
// opacity.
bool shm_init(ShmFrames *frames, struct wl_display *display, struct wl_shm *shm,
              struct wl_surface *surface, bool see_through);
uint32_t *shm_acquire(ShmFrames *frames, int width, int height, int *stride); // NULL on failure
void shm_commit(ShmFrames *frames); // shows the buffer from the last shm_acquire()
// The same buffer, to be shown elsewhere. It must not be drawn to again.
struct wl_buffer *shm_buffer(const ShmFrames *frames);
void shm_shutdown(ShmFrames *frames); // what is on screen stays there

#endif
