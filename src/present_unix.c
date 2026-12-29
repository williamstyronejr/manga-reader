// Linux/BSD: shared memory buffers on Wayland, XPutImage on X11.
#include "present.h"
#include "wayland_shm.h"

#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>

#include <wayland-client.h>

#define GLFW_EXPOSE_NATIVE_WAYLAND
#define GLFW_EXPOSE_NATIVE_X11
#include <GLFW/glfw3native.h>

// ---------------------------------------------------------------- Wayland

static struct {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_shm *shm;
} wl;

static void on_global(void *data, struct wl_registry *registry, uint32_t name,
                      const char *interface, uint32_t version)
{
    (void)data, (void)version;
    if (strcmp(interface, wl_shm_interface.name) == 0)
        wl.shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
}

static void on_global_remove(void *data, struct wl_registry *registry, uint32_t name)
{
    (void)data, (void)registry, (void)name;
}

static const struct wl_registry_listener registry_listener = {
    .global = on_global,
    .global_remove = on_global_remove,
};

static bool wayland_init(GLFWwindow *window)
{
    wl.display = glfwGetWaylandDisplay();
    // A queue of our own, so this roundtrip does not run GLFW's event handlers.
    struct wl_event_queue *queue = wl_display_create_queue(wl.display);
    struct wl_display *wrapper = wl_proxy_create_wrapper(wl.display);
    if (!queue || !wrapper)
        return false;
    wl_proxy_set_queue((struct wl_proxy *)wrapper, queue);
    wl.registry = wl_display_get_registry(wrapper);
    wl_proxy_wrapper_destroy(wrapper);
    wl_registry_add_listener(wl.registry, &registry_listener, NULL);
    wl_display_roundtrip_queue(wl.display, queue);

    // Both outlive the queue, which they never use again.
    if (wl.shm)
        wl_proxy_set_queue((struct wl_proxy *)wl.shm, NULL);
    wl_proxy_set_queue((struct wl_proxy *)wl.registry, NULL);
    wl_event_queue_destroy(queue);
    return wl.shm && shm_init(wl.display, wl.shm, glfwGetWaylandWindow(window));
}

static void wayland_commit(void)
{
    shm_commit();
    wl_display_flush(wl.display);
}

static void wayland_shutdown(void)
{
    shm_shutdown();
    wl_shm_destroy(wl.shm);
    wl_registry_destroy(wl.registry);
}

// ---------------------------------------------------------------- X11

// Loaded at runtime so Wayland sessions do not pay for loading Xlib.
static struct {
    void *lib;
    Display *display;
    Window window;
    GC gc;
    Visual *visual;
    int depth;
    uint32_t *buffer;
    size_t capacity; // pixels
    XImage *(*CreateImage)(Display *, Visual *, unsigned, int, int, char *, unsigned, unsigned,
                           int, int);
    int (*PutImage)(Display *, Drawable, GC, XImage *, int, int, int, int, unsigned, unsigned);
    int (*Free)(void *);
    int (*Flush)(Display *);
} x11;

static bool x11_init(GLFWwindow *window)
{
    x11.lib = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
    if (!x11.lib)
        x11.lib = dlopen("libX11.so", RTLD_LAZY | RTLD_LOCAL);
    if (!x11.lib)
        return false;

    GC (*DefaultGC_)(Display *, int);
    Status (*GetWindowAttributes)(Display *, Window, XWindowAttributes *);
    // POSIX's way to turn dlsym's void* into a function pointer.
    *(void **)&DefaultGC_ = dlsym(x11.lib, "XDefaultGC");
    *(void **)&GetWindowAttributes = dlsym(x11.lib, "XGetWindowAttributes");
    *(void **)&x11.CreateImage = dlsym(x11.lib, "XCreateImage");
    *(void **)&x11.PutImage = dlsym(x11.lib, "XPutImage");
    *(void **)&x11.Free = dlsym(x11.lib, "XFree");
    *(void **)&x11.Flush = dlsym(x11.lib, "XFlush");
    if (!DefaultGC_ || !GetWindowAttributes || !x11.CreateImage || !x11.PutImage || !x11.Free ||
        !x11.Flush)
        return false;

    x11.display = glfwGetX11Display();
    x11.window = glfwGetX11Window(window);
    XWindowAttributes attributes;
    if (!GetWindowAttributes(x11.display, x11.window, &attributes))
        return false;
    x11.visual = attributes.visual;
    x11.depth = attributes.depth;
    x11.gc = DefaultGC_(x11.display, DefaultScreen(x11.display));
    return x11.depth == 24 || x11.depth == 32;
}

static uint32_t *x11_acquire(int width, int height, int *stride)
{
    size_t need = (size_t)width * (size_t)height;
    if (need > x11.capacity) {
        free(x11.buffer);
        x11.buffer = malloc(need * sizeof *x11.buffer);
        x11.capacity = x11.buffer ? need : 0;
    }
    *stride = width;
    return x11.buffer;
}

static void x11_commit(int width, int height)
{
    XImage *image = x11.CreateImage(x11.display, x11.visual, (unsigned)x11.depth, ZPixmap, 0,
                                    (char *)x11.buffer, (unsigned)width, (unsigned)height, 32,
                                    width * 4);
    if (!image)
        return;
    x11.PutImage(x11.display, x11.window, x11.gc, image, 0, 0, 0, 0, (unsigned)width,
                 (unsigned)height);
    x11.Free(image); // the struct only; the pixels are ours
    x11.Flush(x11.display);
}

// ---------------------------------------------------------------- Dispatch

static bool on_wayland;

bool present_init(GLFWwindow *window)
{
    on_wayland = glfwGetPlatform() == GLFW_PLATFORM_WAYLAND;
    return on_wayland ? wayland_init(window) : x11_init(window);
}

uint32_t *present_acquire(int width, int height, int *stride)
{
    return on_wayland ? shm_acquire(width, height, stride)
                      : x11_acquire(width, height, stride);
}

void present_commit(int width, int height)
{
    if (on_wayland)
        wayland_commit();
    else
        x11_commit(width, height);
}

void present_shutdown(void)
{
    if (on_wayland) {
        wayland_shutdown();
    } else {
        free(x11.buffer);
        dlclose(x11.lib);
    }
}
