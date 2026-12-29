// Native Wayland backend. The window appears with a CPU-drawn frame while a
// second thread loads the GPU driver; then OpenGL takes over the same surface.
//
// Relies on compositors that draw title bars themselves and offer fractional
// scaling and cursor shapes (Hyprland, KDE, Sway, ...). On others, such as
// GNOME, wayland_run() declines and the GLFW backend is used.
#include "platform_internal.h"
#include "render_cpu.h"
#include "render_gl.h"
#include "wayland_shm.h"

#include <dlfcn.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <wayland-client.h>
#include <wayland-egl.h>

#include "cursor-shape-v1.h"
#include "fractional-scale-v1.h"
#include "viewporter.h"
#include "xdg-decoration-unstable-v1.h"
#include "xdg-shell.h"

enum { SCALE_ONE = 120 }; // wp_fractional_scale_v1 counts in 120ths

static struct {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct wl_seat *seat;
    struct wl_pointer *pointer;
    struct xdg_wm_base *wm_base;
    struct zxdg_decoration_manager_v1 *decorations;
    struct wp_fractional_scale_manager_v1 *scales;
    struct wp_viewporter *viewporter;
    struct wp_cursor_shape_manager_v1 *cursors;

    struct wl_surface *surface;
    struct wp_viewport *viewport;
    struct wp_fractional_scale_v1 *fractional_scale;
    struct xdg_surface *xdg_surface;
    struct xdg_toplevel *toplevel;
    struct zxdg_toplevel_decoration_v1 *decoration;
    struct wl_callback *frame; // set until the compositor wants another frame

    int width, height; // logical units
    int scale;         // in 120ths
    bool configured;
    bool failed;
} w;

// ---------------------------------------------------------------- GPU loading

// Loaded at runtime: linking to EGL would load the driver before main().
#define EGL_FUNCTIONS(X)                                                                  \
    X(eglGetProcAddress)                                                                  \
    X(eglGetPlatformDisplay)                                                              \
    X(eglInitialize)                                                                      \
    X(eglTerminate)                                                                       \
    X(eglBindAPI)                                                                         \
    X(eglChooseConfig)                                                                    \
    X(eglCreateContext)                                                                   \
    X(eglMakeCurrent)                                                                     \
    X(eglCreateWindowSurface)                                                             \
    X(eglDestroySurface)                                                                  \
    X(eglSwapBuffers)                                                                     \
    X(eglSwapInterval)
#define DECLARE(name) __typeof__(&name) name;

typedef enum { GPU_NONE, GPU_LOADING, GPU_LOADED, GPU_ACTIVE } GpuState;

static struct {
    GpuState state;
    pthread_t thread;
    int wake[2]; // the thread writes one byte when it is done
    struct {
        EGL_FUNCTIONS(DECLARE)
    } egl;
    EGLDisplay display;
    EGLConfig config;
    EGLContext context;
    EGLSurface surface;
    struct wl_egl_window *window;
    int width, height; // of window, in pixels
} gpu;

static bool gpu_load(void)
{
    void *lib = dlopen("libEGL.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!lib)
        return false;
#define LOAD(name)                                                                        \
    *(void **)&gpu.egl.name = dlsym(lib, #name);                                          \
    if (!gpu.egl.name)                                                                    \
        return false;
    EGL_FUNCTIONS(LOAD)

    gpu.display = gpu.egl.eglGetPlatformDisplay(EGL_PLATFORM_WAYLAND_KHR, w.display, NULL);
    if (!gpu.display || !gpu.egl.eglInitialize(gpu.display, NULL, NULL))
        return false;

    const EGLint config[] = {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 0, EGL_NONE,
    };
    const EGLint context[] = {
        EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 3,
        EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE,
    };
    EGLint count = 0;
    if (!gpu.egl.eglBindAPI(EGL_OPENGL_API) ||
        !gpu.egl.eglChooseConfig(gpu.display, config, &gpu.config, 1, &count) || count == 0)
        return false;
    gpu.context = gpu.egl.eglCreateContext(gpu.display, gpu.config, EGL_NO_CONTEXT, context);
    if (!gpu.context ||
        !gpu.egl.eglMakeCurrent(gpu.display, EGL_NO_SURFACE, EGL_NO_SURFACE, gpu.context))
        return false;

    bool ok = gl_init((GlLoader)gpu.egl.eglGetProcAddress);
    // Let go of the context, so the main thread can take it.
    gpu.egl.eglMakeCurrent(gpu.display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    return ok;
}

static void *gpu_thread(void *arg)
{
    (void)arg;
    char ok = (char)gpu_load();
    while (write(gpu.wake[1], &ok, 1) < 0 && errno == EINTR)
        ;
    return NULL;
}

static void gpu_start(void)
{
    if (pipe(gpu.wake) != 0)
        return;
    if (pthread_create(&gpu.thread, NULL, gpu_thread, NULL) != 0) {
        close(gpu.wake[0]);
        close(gpu.wake[1]);
        return;
    }
    gpu.state = GPU_LOADING;
}

// Collects the result of the loading thread, waiting for it if necessary.
static void gpu_finish_loading(void)
{
    char ok = 0;
    pthread_join(gpu.thread, NULL);
    if (read(gpu.wake[0], &ok, 1) != 1)
        ok = 0;
    close(gpu.wake[0]);
    close(gpu.wake[1]);
    gpu.state = ok ? GPU_LOADED : GPU_NONE;
    if (!ok)
        fprintf(stderr, "manga-reader: no OpenGL 3.3, drawing with the CPU instead\n");
    plat.dirty = true;
}

// Moves the window from CPU to GPU drawing.
static bool gpu_take_over(int width, int height)
{
    gpu.window = wl_egl_window_create(w.surface, width, height);
    if (gpu.window)
        gpu.surface = gpu.egl.eglCreateWindowSurface(gpu.display, gpu.config,
                                                     (EGLNativeWindowType)gpu.window, NULL);
    // The API is chosen per thread, so it has to be chosen here again.
    if (!gpu.surface || !gpu.egl.eglBindAPI(EGL_OPENGL_API) ||
        !gpu.egl.eglMakeCurrent(gpu.display, gpu.surface, gpu.surface, gpu.context)) {
        fprintf(stderr, "manga-reader: OpenGL cannot draw to the window, using the CPU\n");
        return false;
    }
    // Never block in eglSwapBuffers: it would hang while the window is hidden.
    // w.frame paces us instead.
    gpu.egl.eglSwapInterval(gpu.display, 0);
    gpu.width = width;
    gpu.height = height;
    return true;
}

static void gpu_shutdown(void)
{
    if (gpu.state == GPU_LOADING)
        gpu_finish_loading();
    if (!gpu.display)
        return;
    gpu.egl.eglMakeCurrent(gpu.display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (gpu.surface)
        gpu.egl.eglDestroySurface(gpu.display, gpu.surface);
    if (gpu.window)
        wl_egl_window_destroy(gpu.window);
    gpu.egl.eglTerminate(gpu.display);
}

// ---------------------------------------------------------------- Drawing

static void on_frame(void *data, struct wl_callback *callback, uint32_t time)
{
    (void)data, (void)time;
    wl_callback_destroy(callback);
    w.frame = NULL;
}

static const struct wl_callback_listener frame_listener = {.done = on_frame};

static void fail(const char *message)
{
    fprintf(stderr, "manga-reader: %s\n", message);
    w.failed = true;
    plat_quit();
}

static void draw_frame(void)
{
    // Rounds halfway up, as the fractional-scale protocol asks.
    int width = (w.width * w.scale + SCALE_ONE / 2) / SCALE_ONE;
    int height = (w.height * w.scale + SCALE_ONE / 2) / SCALE_ONE;
    plat_build_frame(width, height, (float)w.scale / SCALE_ONE);

    bool take_over = gpu.state == GPU_LOADED;
    if (take_over)
        gpu.state = gpu_take_over(width, height) ? GPU_ACTIVE : GPU_NONE;

    // All of this takes effect together with the commit below.
    wp_viewport_set_destination(w.viewport, w.width, w.height);
    w.frame = wl_surface_frame(w.surface);
    wl_callback_add_listener(w.frame, &frame_listener, NULL);

    if (gpu.state == GPU_ACTIVE) {
        if (gpu.width != width || gpu.height != height) {
            wl_egl_window_resize(gpu.window, width, height, 0, 0);
            gpu.width = width;
            gpu.height = height;
        }
        gl_render(&plat.list);
        if (!gpu.egl.eglSwapBuffers(gpu.display, gpu.surface)) {
            fail("the GPU stopped responding");
            return;
        }
        if (take_over)
            shm_shutdown(); // frees the CPU frames
    } else {
        int stride;
        uint32_t *pixels = shm_acquire(width, height, &stride);
        if (!pixels) {
            fail("could not get a window buffer");
            return;
        }
        cpu_render(&plat.list, pixels, stride);
        shm_commit();
    }
    wl_display_flush(w.display);
    if (plat.app->presented)
        plat.app->presented(gpu.state == GPU_ACTIVE, gpu.state != GPU_LOADING);
}

// ---------------------------------------------------------------- Events

static void on_ping(void *data, struct xdg_wm_base *wm_base, uint32_t serial)
{
    (void)data;
    xdg_wm_base_pong(wm_base, serial);
}

static const struct xdg_wm_base_listener wm_base_listener = {.ping = on_ping};

static void on_toplevel_configure(void *data, struct xdg_toplevel *toplevel, int32_t width,
                                  int32_t height, struct wl_array *states)
{
    (void)data, (void)toplevel, (void)states;
    // Zero means the size is ours to pick.
    if (width > 0)
        w.width = width;
    if (height > 0)
        w.height = height;
}

static void on_toplevel_close(void *data, struct xdg_toplevel *toplevel)
{
    (void)data, (void)toplevel;
    plat_quit();
}

static const struct xdg_toplevel_listener toplevel_listener = {
    .configure = on_toplevel_configure,
    .close = on_toplevel_close,
};

static void on_surface_configure(void *data, struct xdg_surface *surface, uint32_t serial)
{
    (void)data;
    // Takes effect with the next commit, so a new frame has to follow.
    xdg_surface_ack_configure(surface, serial);
    w.configured = true;
    plat.dirty = true;
}

static const struct xdg_surface_listener surface_listener = {.configure = on_surface_configure};

static void on_scale(void *data, struct wp_fractional_scale_v1 *object, uint32_t scale)
{
    (void)data, (void)object;
    if ((int)scale != w.scale) {
        w.scale = (int)scale;
        plat.dirty = true;
    }
}

static const struct wp_fractional_scale_v1_listener scale_listener = {.preferred_scale = on_scale};

static void on_pointer_enter(void *data, struct wl_pointer *pointer, uint32_t serial,
                             struct wl_surface *surface, wl_fixed_t x, wl_fixed_t y)
{
    (void)data, (void)surface, (void)x, (void)y;
    // The compositor draws the cursor, so no cursor theme has to be loaded.
    struct wp_cursor_shape_device_v1 *device =
        wp_cursor_shape_manager_v1_get_pointer(w.cursors, pointer);
    wp_cursor_shape_device_v1_set_shape(device, serial, WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT);
    wp_cursor_shape_device_v1_destroy(device);
}

static void on_pointer_leave(void *data, struct wl_pointer *pointer, uint32_t serial,
                             struct wl_surface *surface)
{
    (void)data, (void)pointer, (void)serial, (void)surface;
}

static void on_pointer_motion(void *data, struct wl_pointer *pointer, uint32_t time, wl_fixed_t x,
                              wl_fixed_t y)
{
    (void)data, (void)pointer, (void)time, (void)x, (void)y;
}

static void on_pointer_button(void *data, struct wl_pointer *pointer, uint32_t serial,
                              uint32_t time, uint32_t button, uint32_t state)
{
    (void)data, (void)pointer, (void)serial, (void)time, (void)button, (void)state;
}

static void on_pointer_axis(void *data, struct wl_pointer *pointer, uint32_t time, uint32_t axis,
                            wl_fixed_t value)
{
    (void)data, (void)pointer, (void)time, (void)axis, (void)value;
}

static const struct wl_pointer_listener pointer_listener = {
    .enter = on_pointer_enter,
    .leave = on_pointer_leave,
    .motion = on_pointer_motion,
    .button = on_pointer_button,
    .axis = on_pointer_axis,
};

static void on_seat_capabilities(void *data, struct wl_seat *seat, uint32_t capabilities)
{
    (void)data;
    bool has_pointer = capabilities & WL_SEAT_CAPABILITY_POINTER;
    if (has_pointer && !w.pointer) {
        w.pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(w.pointer, &pointer_listener, NULL);
    } else if (!has_pointer && w.pointer) {
        wl_pointer_destroy(w.pointer);
        w.pointer = NULL;
    }
}

static const struct wl_seat_listener seat_listener = {.capabilities = on_seat_capabilities};

static void on_global(void *data, struct wl_registry *registry, uint32_t name,
                      const char *interface, uint32_t version)
{
    (void)data, (void)version;
#define BIND(field, type)                                                                 \
    if (!w.field && strcmp(interface, type##_interface.name) == 0) {                      \
        w.field = wl_registry_bind(registry, name, &type##_interface, 1);                 \
        return;                                                                           \
    }
    BIND(compositor, wl_compositor)
    BIND(shm, wl_shm)
    BIND(seat, wl_seat)
    BIND(wm_base, xdg_wm_base)
    BIND(decorations, zxdg_decoration_manager_v1)
    BIND(scales, wp_fractional_scale_manager_v1)
    BIND(viewporter, wp_viewporter)
    BIND(cursors, wp_cursor_shape_manager_v1)
}

static void on_global_remove(void *data, struct wl_registry *registry, uint32_t name)
{
    (void)data, (void)registry, (void)name;
}

static const struct wl_registry_listener registry_listener = {
    .global = on_global,
    .global_remove = on_global_remove,
};

// ---------------------------------------------------------------- Setup and loop

static void create_window(void)
{
    w.width = plat.app->width;
    w.height = plat.app->height;
    w.scale = SCALE_ONE;

    w.surface = wl_compositor_create_surface(w.compositor);
    w.viewport = wp_viewporter_get_viewport(w.viewporter, w.surface);
    w.fractional_scale =
        wp_fractional_scale_manager_v1_get_fractional_scale(w.scales, w.surface);
    wp_fractional_scale_v1_add_listener(w.fractional_scale, &scale_listener, NULL);

    xdg_wm_base_add_listener(w.wm_base, &wm_base_listener, NULL);
    w.xdg_surface = xdg_wm_base_get_xdg_surface(w.wm_base, w.surface);
    xdg_surface_add_listener(w.xdg_surface, &surface_listener, NULL);
    w.toplevel = xdg_surface_get_toplevel(w.xdg_surface);
    xdg_toplevel_add_listener(w.toplevel, &toplevel_listener, NULL);
    xdg_toplevel_set_title(w.toplevel, plat.app->title);
    xdg_toplevel_set_app_id(w.toplevel, "manga-reader");
    w.decoration =
        zxdg_decoration_manager_v1_get_toplevel_decoration(w.decorations, w.toplevel);
    zxdg_toplevel_decoration_v1_set_mode(w.decoration,
                                         ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);

    if (w.seat)
        wl_seat_add_listener(w.seat, &seat_listener, NULL);

    // Asks for the first configure; nothing may be drawn before it arrives.
    wl_surface_commit(w.surface);
}

// Sleeps until something happens, then handles it. Returns false if the
// connection to the compositor is gone.
static bool wait_events(void)
{
    if (wl_display_prepare_read(w.display) != 0)
        return wl_display_dispatch_pending(w.display) >= 0; // already had some

    struct pollfd fds[2] = {
        {.fd = wl_display_get_fd(w.display), .events = POLLIN},
        {.fd = gpu.state == GPU_LOADING ? gpu.wake[0] : -1, .events = POLLIN},
    };
    if (wl_display_flush(w.display) < 0 && errno == EAGAIN)
        fds[0].events |= POLLOUT; // the rest is flushed next time around

    int ready = poll(fds, 2, -1);
    if (ready > 0 && fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
        if (wl_display_read_events(w.display) < 0)
            return false;
    } else {
        wl_display_cancel_read(w.display);
        if (ready < 0 && errno != EINTR)
            return false;
    }
    if (ready > 0 && fds[1].revents)
        gpu_finish_loading();
    return wl_display_dispatch_pending(w.display) >= 0;
}

static void destroy_globals(void)
{
#define DESTROY(object, destroy)                                                          \
    if (object)                                                                           \
        destroy(object);
    DESTROY(w.pointer, wl_pointer_destroy)
    DESTROY(w.cursors, wp_cursor_shape_manager_v1_destroy)
    DESTROY(w.viewporter, wp_viewporter_destroy)
    DESTROY(w.scales, wp_fractional_scale_manager_v1_destroy)
    DESTROY(w.decorations, zxdg_decoration_manager_v1_destroy)
    DESTROY(w.wm_base, xdg_wm_base_destroy)
    DESTROY(w.seat, wl_seat_destroy)
    DESTROY(w.shm, wl_shm_destroy)
    DESTROY(w.compositor, wl_compositor_destroy)
    DESTROY(w.registry, wl_registry_destroy)
}

bool wayland_run(int *exit_code)
{
    w.display = wl_display_connect(NULL);
    if (!w.display)
        return false;
    w.registry = wl_display_get_registry(w.display);
    wl_registry_add_listener(w.registry, &registry_listener, NULL);
    if (wl_display_roundtrip(w.display) < 0 || !w.compositor || !w.shm || !w.wm_base ||
        !w.decorations || !w.scales || !w.viewporter || !w.cursors) {
        destroy_globals();
        wl_display_disconnect(w.display);
        return false;
    }

    create_window();
    wl_display_flush(w.display); // let the compositor work while we continue
    if (!plat.app->cpu_only)
        gpu_start();
    if (!shm_init(w.display, w.shm, w.surface))
        fail("could not set up window buffers");

    while (!plat.quit) {
        if (plat.dirty && w.configured && !w.frame) {
            draw_frame();
        } else if (!wait_events()) {
            fail("lost the connection to the compositor");
        }
    }

    // Take the window away first: if the GPU is still loading, we have to wait.
    if (w.frame)
        wl_callback_destroy(w.frame);
    zxdg_toplevel_decoration_v1_destroy(w.decoration);
    xdg_toplevel_destroy(w.toplevel);
    xdg_surface_destroy(w.xdg_surface);
    wl_display_flush(w.display);

    if (gpu.state != GPU_ACTIVE)
        shm_shutdown();
    gpu_shutdown();
    wp_fractional_scale_v1_destroy(w.fractional_scale);
    wp_viewport_destroy(w.viewport);
    wl_surface_destroy(w.surface);
    destroy_globals();
    wl_display_disconnect(w.display);
    *exit_code = w.failed ? EXIT_FAILURE : EXIT_SUCCESS;
    return true;
}
