#define _GNU_SOURCE // memfd_create
#include "wayland_shm.h"

#include <stddef.h>
#include <sys/mman.h>
#include <unistd.h>

#include <wayland-client.h>

// The compositor may keep reading a buffer after we commit it, so we rotate.
typedef struct {
    struct wl_shm_pool *pool;
    struct wl_buffer *buffer;
    uint32_t *pixels;
    size_t capacity; // bytes
    int width, height;
    bool busy;
} Slot;

static struct {
    struct wl_display *display;
    struct wl_surface *surface;
    // Buffer releases arrive on a private queue, so waiting for one never runs
    // the window's own event handlers.
    struct wl_event_queue *queue;
    struct wl_shm *shm; // wrapper: everything created from it uses the queue
    Slot slots[3];
    Slot *current;
} s;

static void on_release(void *data, struct wl_buffer *buffer)
{
    (void)buffer;
    ((Slot *)data)->busy = false;
}

static const struct wl_buffer_listener buffer_listener = {.release = on_release};

bool shm_init(struct wl_display *display, struct wl_shm *shm, struct wl_surface *surface)
{
    s.display = display;
    s.surface = surface;
    s.queue = wl_display_create_queue(display);
    s.shm = wl_proxy_create_wrapper(shm);
    if (!s.queue || !s.shm)
        return false;
    wl_proxy_set_queue((struct wl_proxy *)s.shm, s.queue);
    return true;
}

static void slot_free(Slot *slot)
{
    if (slot->buffer)
        wl_buffer_destroy(slot->buffer);
    if (slot->pool)
        wl_shm_pool_destroy(slot->pool);
    if (slot->pixels)
        munmap(slot->pixels, slot->capacity);
    *slot = (Slot){0};
}

static bool slot_resize(Slot *slot, int width, int height)
{
    size_t size = (size_t)width * (size_t)height * 4;
    if (size > INT32_MAX)
        return false;

    if (size > slot->capacity) {
        slot_free(slot);
        int fd = memfd_create("manga-reader-frame", MFD_CLOEXEC);
        if (fd < 0)
            return false;
        void *map = MAP_FAILED;
        if (ftruncate(fd, (off_t)size) == 0)
            map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (map == MAP_FAILED) {
            close(fd);
            return false;
        }
        slot->pool = wl_shm_create_pool(s.shm, fd, (int32_t)size);
        close(fd);
        slot->pixels = map;
        slot->capacity = size;
    } else if (slot->buffer) {
        wl_buffer_destroy(slot->buffer);
    }

    slot->buffer = wl_shm_pool_create_buffer(slot->pool, 0, width, height, width * 4,
                                             WL_SHM_FORMAT_XRGB8888);
    wl_buffer_add_listener(slot->buffer, &buffer_listener, slot);
    slot->width = width;
    slot->height = height;
    return true;
}

uint32_t *shm_acquire(int width, int height, int *stride)
{
    wl_display_dispatch_queue_pending(s.display, s.queue);
    s.current = NULL;
    while (!s.current) {
        for (size_t i = 0; i < sizeof s.slots / sizeof *s.slots; i++) {
            if (!s.slots[i].busy) {
                s.current = &s.slots[i];
                break;
            }
        }
        if (!s.current && wl_display_dispatch_queue(s.display, s.queue) < 0)
            return NULL;
    }

    Slot *slot = s.current;
    if ((slot->width != width || slot->height != height) && !slot_resize(slot, width, height))
        return NULL;
    *stride = width;
    return slot->pixels;
}

void shm_commit(void)
{
    s.current->busy = true;
    wl_surface_attach(s.surface, s.current->buffer, 0, 0);
    wl_surface_damage(s.surface, 0, 0, INT32_MAX, INT32_MAX);
    wl_surface_commit(s.surface);
}

void shm_shutdown(void)
{
    // Destroying a buffer the compositor still shows is allowed as long as its
    // pixels do not change, and unmapping our view does not change them.
    for (size_t i = 0; i < sizeof s.slots / sizeof *s.slots; i++)
        slot_free(&s.slots[i]);
    if (s.shm)
        wl_proxy_wrapper_destroy(s.shm);
    if (s.queue)
        wl_event_queue_destroy(s.queue);
    s.shm = NULL;
    s.queue = NULL;
}
