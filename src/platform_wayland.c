// Native Wayland backend. The window appears with a CPU-drawn frame while a
// second thread loads the GPU driver; then OpenGL takes over the same surface.
//
// Most compositors draw title bars themselves (Hyprland, KDE, Sway, ...). For others, such as
// that of GNOME, wayland_frame.c does. Relies on those that offer fractional scaling; on others
// wayland_run() declines and the GLFW backend is used.
#include "gnome_settings.h"
#include "last_frame.h"
#include "platform_internal.h"
#include "render_cpu.h"
#include "render_gl.h"
#include "touch.h"
#include "wayland_cursor.h"
#include "wayland_frame.h"
#include "wayland_shm.h"
#include "wayland_text.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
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
#include "pointer-gestures-unstable-v1.h"
#include "viewporter.h"
#include "xdg-decoration-unstable-v1.h"
#include "xdg-shell.h"

enum {
    SCALE_ONE = 120,    // wp_fractional_scale_v1 counts in 120ths
    SHELL_VERSION = 5,  // the first that tells what the compositor can do
    SEAT_VERSION = 5,   // the first that groups pointer events into frames
    MIN_WIDTH = 360,    // of a window with our own title bar, in logical units
    MIN_HEIGHT = 280,
    WHEEL_STEP = 120,   // logical units per wheel click, which reports 10 to 15
    MAIN_BUTTON = 0x110, // BTN_LEFT in linux/input-event-codes.h
    SECOND_BUTTON = 0x111,
    SIDE_BUTTON = 0x113, // BTN_SIDE and BTN_BACK: mice differ in what they send
    BACK_BUTTON = 0x116,
    KEY_CODE_A = 30,
    KEY_CODE_D = 32,
    KEY_CODE_F = 33,
    KEY_CODE_V = 47,
    MAX_PASTE = 64 * 1024,
    SHIFT = 1,           // bits for these keys, the same in every keyboard layout
    CONTROL = 4
};
// How often to redraw while the GPU is loading. Drawing with the CPU takes time
// away from the loading, so only the size of the window has to be right at once.
#define LOADING_FRAME_NS 150000000u
// Until the next frame after one that changed nothing: the compositor only asks for another
// after one that it got. A mouse can move a thousand times a second.
#define SAME_FRAME_NS 16000000u

typedef enum { NOBODY, APP, FRAME } Owner;

static struct {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct wl_subcompositor *subcompositor;
    struct wl_seat *seat;
    struct wl_pointer *pointer;
    struct wl_keyboard *keyboard;
    struct wl_touch *touch;
    struct xdg_wm_base *wm_base;
    struct zxdg_decoration_manager_v1 *decorations;
    struct wp_fractional_scale_manager_v1 *scales;
    struct wp_viewporter *viewporter;
    struct wp_cursor_shape_manager_v1 *cursors;
    struct zwp_pointer_gestures_v1 *gestures; // of touchpads; may be missing
    struct zwp_pointer_gesture_pinch_v1 *pinch;
    struct wl_data_device_manager *data_manager; // the clipboard; may be missing
    struct wl_data_device *data_device;
    struct wl_data_offer *new_offer, *clipboard;
    const char *new_type, *clipboard_type; // the best kind of text on offer, or NULL
    int paste; // the program that owns the clipboard writes to this, or -1
    char *pasted;
    size_t pasted_size;

    struct wl_surface *surface;
    struct wp_viewport *viewport;
    struct wp_fractional_scale_v1 *fractional_scale;
    struct xdg_surface *xdg_surface;
    struct xdg_toplevel *toplevel;
    struct zxdg_toplevel_decoration_v1 *decoration; // NULL if we have to draw it
    ShmFrames frames; // drawn by the CPU
    struct wl_callback *frame; // set until the compositor wants another frame

    int width, height; // logical units, without our own title bar
    int free_width, free_height; // the same when it was last neither maximized nor the like
    // What the compositor has asked for; takes effect with on_surface_configure.
    int wanted_width, wanted_height, most_width, most_height; // 0: for us to choose
    bool draw_own_frame;
    FrameState state;
    int settings; // to read the GnomeSettings from, or -1
    int scale;         // in 120ths
    bool configured;
    bool resized;        // the frame on screen has the wrong size or scale
    uint64_t next_frame; // not before then, unless resized; ns
    LastFrame last;      // drawn by the GPU
    bool failed;

    struct wl_surface *under; // the surface with the pointer, or NULL
    // Who knows about the pointer: the app, our title bar, or nobody. While the button is held
    // it stays with the one that was clicked, wherever it goes. Most compositors see to that
    // themselves, but that of GNOME does not between surfaces of one window.
    Owner pointer_at, held_by;
    struct wl_surface *touched; // the one of our frame that a finger was last put down on
    uint32_t entered;         // serial of the event with which it came there
    uint32_t cursor;          // its shape
    float x, y; // pointer, in logical units from the corner of w.surface
    float pinched; // by how much since two fingers were put on the touchpad
    struct {
        bool moved, clicked, released, back, menu, wheel;
        uint32_t serial, time; // of the last button
        float scroll;
        int steps;
    } pending; // what the current pointer frame has brought so far

    bool control, shift; // whether these are held down
    uint32_t held; // code of the key to repeat, or 0
    uint64_t repeat_at;                  // ns
    uint64_t repeat_delay, repeat_every; // ns; every is 0 if switched off

    int wake[2]; // written to by other threads to interrupt poll()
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
    w.next_frame = 0;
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

static bool should_draw(void)
{
    if (!plat.dirty || !w.configured || w.frame)
        return false;
    return w.resized || plat_now_ns() >= w.next_frame;
}

static void draw_frame(void)
{
    // Rounds halfway up, as the fractional-scale protocol asks.
    int width = (w.width * w.scale + SCALE_ONE / 2) / SCALE_ONE;
    int height = (w.height * w.scale + SCALE_ONE / 2) / SCALE_ONE;
    plat_build_frame(width, height, (float)w.scale / SCALE_ONE);
    w.resized = false;
    w.next_frame = gpu.state == GPU_LOADING ? plat_now_ns() + LOADING_FRAME_NS : 0;
    if (gpu.state == GPU_ACTIVE && last_frame_is(&w.last, &plat.list)) {
        w.next_frame = plat_now_ns() + SAME_FRAME_NS;
        if (frame_changed()) {
            if (!frame_draw(w.width, w.height, w.scale))
                fail("could not draw the title bar");
            wl_surface_commit(w.surface);
            wl_display_flush(w.display);
        }
        return;
    }

    bool take_over = gpu.state == GPU_LOADED;
    if (take_over)
        gpu.state = gpu_take_over(width, height) ? GPU_ACTIVE : GPU_NONE;

    // All of this takes effect together with the commit below.
    if (!frame_draw(w.width, w.height, w.scale)) {
        fail("could not draw the title bar");
        return;
    }
    wp_viewport_set_destination(w.viewport, w.width, w.height);
    w.frame = wl_surface_frame(w.surface);
    wl_callback_add_listener(w.frame, &frame_listener, NULL);

    if (gpu.state == GPU_ACTIVE) {
        if (gpu.width != width || gpu.height != height) {
            wl_egl_window_resize(gpu.window, width, height, 0, 0);
            gpu.width = width;
            gpu.height = height;
        }
        if (gl_render(&plat.list)) {
            last_frame_set(&w.last, &plat.list);
        } else {
            last_frame_forget(&w.last);
            plat.dirty = true;
        }
        if (!gpu.egl.eglSwapBuffers(gpu.display, gpu.surface)) {
            fail("the GPU stopped responding");
            return;
        }
        if (take_over)
            shm_shutdown(&w.frames);
    } else {
        int stride;
        uint32_t *pixels = shm_acquire(&w.frames, width, height, &stride);
        if (!pixels) {
            fail("could not get a window buffer");
            return;
        }
        cpu_render(&plat.list, pixels, stride);
        shm_commit(&w.frames);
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
    (void)data, (void)toplevel;
    w.wanted_width = width;
    w.wanted_height = height;
    w.state.active = w.state.maximized = w.state.fullscreen = false;
    w.state.tiled = 0;
    const uint32_t *all = states->data;
    for (size_t i = 0; i < states->size / sizeof *all; i++) {
        switch (all[i]) {
        case XDG_TOPLEVEL_STATE_ACTIVATED: w.state.active = true; break;
        case XDG_TOPLEVEL_STATE_MAXIMIZED: w.state.maximized = true; break;
        case XDG_TOPLEVEL_STATE_FULLSCREEN: w.state.fullscreen = true; break;
        case XDG_TOPLEVEL_STATE_TILED_LEFT: w.state.tiled |= EDGE_LEFT; break;
        case XDG_TOPLEVEL_STATE_TILED_RIGHT: w.state.tiled |= EDGE_RIGHT; break;
        case XDG_TOPLEVEL_STATE_TILED_TOP: w.state.tiled |= EDGE_TOP; break;
        case XDG_TOPLEVEL_STATE_TILED_BOTTOM: w.state.tiled |= EDGE_BOTTOM; break;
        default: break;
        }
    }
}

static void on_toplevel_close(void *data, struct xdg_toplevel *toplevel)
{
    (void)data, (void)toplevel;
    plat_quit();
}

static void on_toplevel_bounds(void *data, struct xdg_toplevel *toplevel, int32_t width,
                               int32_t height)
{
    (void)data, (void)toplevel;
    w.most_width = width;
    w.most_height = height;
}

static void on_toplevel_capabilities(void *data, struct xdg_toplevel *toplevel,
                                     struct wl_array *capabilities)
{
    (void)data, (void)toplevel;
    w.state.no_minimize = w.state.no_maximize = w.state.no_menu = true;
    const uint32_t *all = capabilities->data;
    for (size_t i = 0; i < capabilities->size / sizeof *all; i++) {
        if (all[i] == XDG_TOPLEVEL_WM_CAPABILITIES_MINIMIZE)
            w.state.no_minimize = false;
        else if (all[i] == XDG_TOPLEVEL_WM_CAPABILITIES_MAXIMIZE)
            w.state.no_maximize = false;
        else if (all[i] == XDG_TOPLEVEL_WM_CAPABILITIES_WINDOW_MENU)
            w.state.no_menu = false;
    }
}

static const struct xdg_toplevel_listener toplevel_listener = { // up to SHELL_VERSION
    .configure = on_toplevel_configure,
    .close = on_toplevel_close,
    .configure_bounds = on_toplevel_bounds,
    .wm_capabilities = on_toplevel_capabilities,
};

static void on_decoration(void *data, struct zxdg_toplevel_decoration_v1 *decoration,
                          uint32_t mode)
{
    (void)data, (void)decoration;
    w.draw_own_frame = w.subcompositor && mode == ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE;
}

static const struct zxdg_toplevel_decoration_v1_listener decoration_listener = {
    .configure = on_decoration};

static void update_frame(void)
{
    if (w.draw_own_frame && !frame_is_open()) {
        FrameWindow window = {
            .display = w.display, .compositor = w.compositor, .subcompositor = w.subcompositor,
            .shm = w.shm, .viewporter = w.viewporter, .seat = w.seat, .surface = w.surface,
            .xdg_surface = w.xdg_surface, .toplevel = w.toplevel};
        if (!frame_open(&window)) {
            fail("could not make a title bar");
            return;
        }
        xdg_toplevel_set_min_size(w.toplevel, MIN_WIDTH, MIN_HEIGHT);
    } else if (!w.draw_own_frame && frame_is_open()) {
        frame_close();
        w.under = w.touched = NULL;
        xdg_toplevel_set_min_size(w.toplevel, 0, 0);
    }
    frame_set_state(&w.state);
}

static void on_surface_configure(void *data, struct xdg_surface *surface, uint32_t serial)
{
    (void)data;
    bool had_frame = frame_is_open();
    update_frame();
    int bar = frame_height(), width = w.wanted_width, height = w.wanted_height - bar;
    if (w.wanted_width <= 0) {
        width = w.free_width;
        if (w.most_width > 0 && width > w.most_width)
            width = w.most_width;
    }
    if (w.wanted_height <= 0) {
        height = w.free_height;
        if (w.most_height > bar && height > w.most_height - bar)
            height = w.most_height - bar;
    }
    height = height > 0 ? height : 1;
    if (!w.state.maximized && !w.state.fullscreen && !w.state.tiled) {
        w.free_width = width;
        w.free_height = height;
    }
    w.resized = w.resized || width != w.width || height != w.height;
    w.width = width;
    w.height = height;
    if (had_frame && !frame_is_open())
        xdg_surface_set_window_geometry(surface, 0, 0, width, height);

    // Takes effect with the next commit, so a new frame has to follow.
    xdg_surface_ack_configure(surface, serial);
    last_frame_forget(&w.last);
    w.configured = true;
    plat.dirty = true;
}

static const struct xdg_surface_listener surface_listener = {.configure = on_surface_configure};

static void on_scale(void *data, struct wp_fractional_scale_v1 *object, uint32_t scale)
{
    (void)data, (void)object;
    if ((int)scale != w.scale) {
        w.scale = (int)scale;
        w.resized = true;
        plat.dirty = true;
    }
}

static const struct wp_fractional_scale_v1_listener scale_listener = {.preferred_scale = on_scale};

static void show_cursor(void)
{
    uint32_t shape = w.pointer_at == FRAME ? frame_cursor()
                                           : (uint32_t)WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT;
    if (shape != w.cursor && w.pointer)
        cursor_show(w.pointer, w.entered, shape, w.scale);
    w.cursor = shape;
}

static void place_pointer(wl_fixed_t x, wl_fixed_t y)
{
    w.x = (float)wl_fixed_to_double(x);
    w.y = (float)wl_fixed_to_double(y);
    frame_locate(w.under, &w.x, &w.y);
    w.pending.moved = true;
}

static void on_pointer_enter(void *data, struct wl_pointer *pointer, uint32_t serial,
                             struct wl_surface *surface, wl_fixed_t x, wl_fixed_t y)
{
    (void)data, (void)pointer;
    w.under = surface;
    w.entered = serial;
    w.cursor = 0; // it has to be chosen each time
    place_pointer(x, y);
}

static void on_pointer_leave(void *data, struct wl_pointer *pointer, uint32_t serial,
                             struct wl_surface *surface)
{
    (void)data, (void)pointer, (void)serial, (void)surface;
    w.under = NULL; // see check_pointer
    w.pending.moved = false;
}

static void on_pointer_motion(void *data, struct wl_pointer *pointer, uint32_t time, wl_fixed_t x,
                              wl_fixed_t y)
{
    (void)data, (void)pointer, (void)time;
    place_pointer(x, y);
}

static void give_pointer(Owner to)
{
    if (w.pointer_at == APP && to != APP)
        plat_event((Event){.type = EVENT_POINTER_LEFT});
    if (w.pointer_at == FRAME && to != FRAME)
        frame_pointer_left();
    w.pointer_at = to;
}

// The pointer may have gone from one of our surfaces to another, so this waits until all
// events that came together have been looked at.
static void check_pointer(void)
{
    if (w.under || w.pointer_at == NOBODY)
        return;
    w.held_by = NOBODY;
    give_pointer(NOBODY);
    plat.dirty = plat.dirty || frame_changed();
}

static void on_pointer_button(void *data, struct wl_pointer *pointer, uint32_t serial,
                              uint32_t time, uint32_t button, uint32_t state)
{
    (void)data, (void)pointer;
    bool pressed = state == WL_POINTER_BUTTON_STATE_PRESSED;
    w.pending.serial = serial;
    w.pending.time = time;
    if (button == MAIN_BUTTON && pressed)
        w.pending.clicked = true;
    else if (button == MAIN_BUTTON)
        w.pending.released = true;
    else if (pressed && button == SECOND_BUTTON)
        w.pending.menu = true;
    else if (pressed && (button == SIDE_BUTTON || button == BACK_BUTTON))
        w.pending.back = true;
}

static void on_pointer_axis(void *data, struct wl_pointer *pointer, uint32_t time, uint32_t axis,
                            wl_fixed_t value)
{
    (void)data, (void)pointer, (void)time;
    if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL)
        w.pending.scroll += (float)wl_fixed_to_double(value);
}

static void on_pointer_axis_source(void *data, struct wl_pointer *pointer, uint32_t source)
{
    (void)data, (void)pointer;
    w.pending.wheel = source == WL_POINTER_AXIS_SOURCE_WHEEL;
}

static void on_pointer_axis_stop(void *data, struct wl_pointer *pointer, uint32_t time,
                                 uint32_t axis)
{
    (void)data, (void)pointer, (void)time, (void)axis;
}

static void on_pointer_axis_discrete(void *data, struct wl_pointer *pointer, uint32_t axis,
                                     int32_t steps)
{
    (void)data, (void)pointer;
    if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL)
        w.pending.steps += steps;
}

// Everything since the last frame belongs together.
static void on_pointer_frame(void *data, struct wl_pointer *pointer)
{
    (void)data, (void)pointer;
    float scale = (float)w.scale / SCALE_ONE;
    __typeof__(w.pending) p = w.pending;
    memset(&w.pending, 0, sizeof w.pending);
    if (!w.under)
        return;
    Owner owner = w.held_by ? w.held_by : frame_owns(w.under) ? FRAME : APP;
    if (owner != w.pointer_at)
        p.moved = true;
    give_pointer(owner);
    if (p.clicked)
        w.held_by = owner;
    if (p.released)
        w.held_by = NOBODY;
    if (owner == FRAME) {
        bool taken = p.moved && frame_pointer(w.x, w.y);
        if (p.clicked)
            taken = frame_pressed(p.serial, p.time) || taken;
        if (p.released)
            frame_released();
        if (p.menu)
            frame_menu(p.serial);
        if (taken)
            w.held_by = NOBODY;
        plat.dirty = plat.dirty || frame_changed();
    }
    show_cursor();
    if (owner != APP)
        return;
    if (p.moved)
        plat_event((Event){.type = EVENT_POINTER, .x = w.x * scale, .y = w.y * scale});
    if (p.clicked)
        plat_event((Event){.type = EVENT_CLICK, .x = w.x * scale, .y = w.y * scale});
    if (p.released)
        plat_event((Event){.type = EVENT_RELEASE, .x = w.x * scale, .y = w.y * scale});
    if (p.back)
        plat_event((Event){.type = EVENT_KEY, .key = KEY_BACK});
    if (p.wheel && p.steps)
        plat_event((Event){.type = EVENT_SCROLL, .amount = (float)(p.steps * WHEEL_STEP),
                           .control = w.control});
    else if (p.scroll != 0)
        plat_event((Event){.type = EVENT_SCROLL, .amount = p.scroll, .smooth = !p.wheel,
                           .control = w.control});
}

static const struct wl_pointer_listener pointer_listener = {
    .enter = on_pointer_enter,
    .leave = on_pointer_leave,
    .motion = on_pointer_motion,
    .button = on_pointer_button,
    .axis = on_pointer_axis,
    .frame = on_pointer_frame,
    .axis_source = on_pointer_axis_source,
    .axis_stop = on_pointer_axis_stop,
    .axis_discrete = on_pointer_axis_discrete,
};

static void on_pinch_begin(void *data, struct zwp_pointer_gesture_pinch_v1 *pinch,
                           uint32_t serial, uint32_t time, struct wl_surface *surface,
                           uint32_t fingers)
{
    (void)data, (void)pinch, (void)serial, (void)time, (void)fingers;
    w.pinched = surface == w.surface ? 1 : 0;
}

static void on_pinch_update(void *data, struct zwp_pointer_gesture_pinch_v1 *pinch, uint32_t time,
                            wl_fixed_t dx, wl_fixed_t dy, wl_fixed_t all, wl_fixed_t rotation)
{
    (void)data, (void)pinch, (void)time, (void)dx, (void)dy, (void)rotation;
    float scale = (float)w.scale / SCALE_ONE, pinched = (float)wl_fixed_to_double(all);
    if (pinched <= 0 || w.pinched <= 0)
        return;
    plat_event((Event){.type = EVENT_ZOOM, .x = w.x * scale, .y = w.y * scale, .smooth = true,
                       .zoom = pinched / w.pinched});
    w.pinched = pinched;
}

static void on_pinch_end(void *data, struct zwp_pointer_gesture_pinch_v1 *pinch, uint32_t serial,
                         uint32_t time, int32_t cancelled)
{
    (void)data, (void)pinch, (void)serial, (void)time, (void)cancelled;
}

static const struct zwp_pointer_gesture_pinch_v1_listener pinch_listener = {
    .begin = on_pinch_begin,
    .update = on_pinch_update,
    .end = on_pinch_end,
};

static void on_touch_down(void *data, struct wl_touch *touch, uint32_t serial, uint32_t time,
                          struct wl_surface *surface, int32_t id, wl_fixed_t x, wl_fixed_t y)
{
    (void)data, (void)touch;
    if (frame_owns(surface)) {
        float at_x = (float)wl_fixed_to_double(x), at_y = (float)wl_fixed_to_double(y);
        frame_locate(surface, &at_x, &at_y);
        w.touched = surface;
        frame_touch_down(id, serial, time, at_x, at_y);
        plat.dirty = plat.dirty || frame_changed();
        return;
    }
    float scale = (float)w.scale / SCALE_ONE;
    touch_down(plat_event, id, (float)wl_fixed_to_double(x) * scale,
               (float)wl_fixed_to_double(y) * scale, scale);
}

static void on_touch_up(void *data, struct wl_touch *touch, uint32_t serial, uint32_t time,
                        int32_t id)
{
    (void)data, (void)touch, (void)serial, (void)time;
    touch_up(plat_event, id);
    frame_touch_up(id);
    plat.dirty = plat.dirty || frame_changed();
}

static void on_touch_motion(void *data, struct wl_touch *touch, uint32_t time, int32_t id,
                            wl_fixed_t x, wl_fixed_t y)
{
    (void)data, (void)touch, (void)time;
    float scale = (float)w.scale / SCALE_ONE;
    float at_x = (float)wl_fixed_to_double(x), at_y = (float)wl_fixed_to_double(y);
    touch_move(plat_event, id, at_x * scale, at_y * scale);
    // Each of the two ignores a finger that was not put down on it.
    frame_locate(w.touched, &at_x, &at_y);
    frame_touch_moved(id, at_x, at_y);
    plat.dirty = plat.dirty || frame_changed();
}

static void on_touch_frame(void *data, struct wl_touch *touch)
{
    (void)data, (void)touch;
}

static void on_touch_cancel(void *data, struct wl_touch *touch)
{
    (void)data, (void)touch;
    touch_cancel(plat_event);
    frame_touch_cancelled();
    plat.dirty = plat.dirty || frame_changed();
}

static const struct wl_touch_listener touch_listener = { // up to SEAT_VERSION
    .down = on_touch_down,
    .up = on_touch_up,
    .motion = on_touch_motion,
    .frame = on_touch_frame,
    .cancel = on_touch_cancel,
};

// Codes from linux/input-event-codes.h. These keys mean the same in every
// keyboard layout, so the layout does not have to be loaded before something is
// typed.
static Key translate_key(uint32_t code)
{
    switch (code) {
    case 105: return KEY_LEFT;
    case 106: return KEY_RIGHT;
    case 103: return KEY_UP;
    case 108: return KEY_DOWN;
    case 104: return KEY_PAGE_UP;
    case 57: // space
    case 109: return KEY_PAGE_DOWN;
    case 102: return KEY_HOME;
    case 107: return KEY_END;
    case 96: // on the number pad
    case 28: return KEY_ENTER;
    case 14: return KEY_BACKSPACE;
    case 111: return KEY_DELETE;
    case 1: return KEY_BACK;
    case 59: return KEY_HELP; // F1
    case 63: return KEY_F5;
    // These are places on the keyboard, named after the US layout. For zooming,
    // the number pad works in every layout.
    case 2: return KEY_1;
    case 3: return KEY_2;
    case 4: return KEY_3;
    case KEY_CODE_A: return KEY_A;
    case KEY_CODE_D: return KEY_D;
    case KEY_CODE_F: return KEY_F;
    case 38: return KEY_L;
    case 24: return KEY_O;
    case 19: return KEY_R;
    case 31: return KEY_S;
    case 20: return KEY_T;
    case 13:
    case 78: return KEY_ZOOM_IN;
    case 12:
    case 74: return KEY_ZOOM_OUT;
    case 11:
    case 82: return KEY_ZOOM_RESET;
    default: return KEY_NONE;
    }
}

static void on_keymap(void *data, struct wl_keyboard *keyboard, uint32_t format, int32_t fd,
                      uint32_t size)
{
    (void)data, (void)keyboard;
    if (format == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1)
        wayland_text_keymap(fd, size);
    else
        close(fd);
}

static void on_keyboard_enter(void *data, struct wl_keyboard *keyboard, uint32_t serial,
                              struct wl_surface *surface, struct wl_array *keys)
{
    (void)data, (void)keyboard, (void)serial, (void)surface, (void)keys;
}

static void on_keyboard_leave(void *data, struct wl_keyboard *keyboard, uint32_t serial,
                              struct wl_surface *surface)
{
    (void)data, (void)keyboard, (void)serial, (void)surface;
    w.held = 0;
    w.control = w.shift = false;
    wayland_text_modifiers(0, 0, 0, 0); // sent again when we get the keyboard back
    plat_event((Event){.type = EVENT_KEY_RELEASE});
}

// Returns whether the key does something that repeats.
static bool press_key(uint32_t code, bool repeated)
{
    if (plat.text_input && !w.control) {
        char text[64];
        if (wayland_text_type(code, text, sizeof text)) {
            if (text[0])
                plat_event((Event){.type = EVENT_TEXT, .text = text});
            return true;
        }
    }
    if (w.control) { // go by the letter that is on the key
        static const struct {
            char letter;
            uint32_t code;
        } letters[] = {{'a', KEY_CODE_A}, {'d', KEY_CODE_D}, {'f', KEY_CODE_F}, {'v', KEY_CODE_V}};
        char letter = wayland_text_letter(code);
        uint32_t place = code;
        for (size_t i = 0; letter && i < sizeof letters / sizeof *letters; i++)
            if (letters[i].code == place)
                code = 0; // unless that letter really is there
        for (size_t i = 0; letter && i < sizeof letters / sizeof *letters; i++)
            if (letters[i].letter == letter)
                code = letters[i].code;
        if (code == KEY_CODE_V && !repeated)
            plat_paste();
    }
    Key key = translate_key(code);
    if (w.shift && !w.control && wayland_text_is_question_mark(code))
        key = KEY_HELP;
    if (key)
        plat_event((Event){.type = EVENT_KEY, .key = key, .control = w.control});
    return key != KEY_NONE && key != KEY_HELP;
}

static void on_key(void *data, struct wl_keyboard *keyboard, uint32_t serial, uint32_t time,
                   uint32_t code, uint32_t state)
{
    (void)data, (void)keyboard, (void)serial, (void)time;
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED) {
        if (code == w.held)
            w.held = 0;
        Key key = translate_key(code);
        if (key)
            plat_event((Event){.type = EVENT_KEY_RELEASE, .key = key});
        return;
    }
    bool text_input = plat.text_input;
    w.repeat_at = plat_now_ns() + w.repeat_delay;
    w.held = press_key(code, false) ? code : 0;
    if (plat.text_input != text_input)
        w.held = 0; // it would mean something else now
}

static void on_modifiers(void *data, struct wl_keyboard *keyboard, uint32_t serial,
                         uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group)
{
    (void)data, (void)keyboard, (void)serial;
    w.control = depressed & CONTROL;
    w.shift = (depressed | latched) & SHIFT;
    wayland_text_modifiers(depressed, latched, locked, group);
}

static void on_repeat_info(void *data, struct wl_keyboard *keyboard, int32_t rate, int32_t delay)
{
    (void)data, (void)keyboard;
    w.repeat_every = rate > 0 ? 1000000000u / (uint32_t)rate : 0;
    w.repeat_delay = (uint64_t)delay * 1000000u;
}

static const struct wl_keyboard_listener keyboard_listener = {
    .keymap = on_keymap,
    .enter = on_keyboard_enter,
    .leave = on_keyboard_leave,
    .key = on_key,
    .modifiers = on_modifiers,
    .repeat_info = on_repeat_info,
};

// Wayland leaves repeating held keys to us. Returns how many ms poll() may
// sleep, or -1 for as long as it likes.
static int repeat_key(void)
{
    if (!w.held || !w.repeat_every)
        return -1;
    uint64_t now = plat_now_ns();
    if (now >= w.repeat_at) {
        if (!press_key(w.held, true))
            w.held = 0;
        // After a hiccup, carry on from now instead of catching up.
        w.repeat_at = now + w.repeat_every;
    }
    return (int)((w.repeat_at - now + 999999) / 1000000);
}

// ---------------------------------------------------------------- Clipboard

static void on_offer_type(void *data, struct wl_data_offer *offer, const char *type)
{
    (void)data;
    static const char *const types[] = {"text/plain;charset=utf-8", "UTF8_STRING", "text/plain"};
    for (int i = 0; i < 3 && offer == w.new_offer && w.new_type != types[i]; i++)
        if (strcmp(type, types[i]) == 0) { // better than what we have
            w.new_type = types[i];
            break;
        }
}

static void on_offer_actions(void *data, struct wl_data_offer *offer, uint32_t actions)
{
    (void)data, (void)offer, (void)actions;
}

static const struct wl_data_offer_listener offer_listener = {
    .offer = on_offer_type,
    .source_actions = on_offer_actions,
    .action = on_offer_actions,
};

// What this is for only follows: the clipboard, or something dragged over us.
static void on_new_offer(void *data, struct wl_data_device *device, struct wl_data_offer *offer)
{
    (void)data, (void)device;
    if (w.new_offer)
        wl_data_offer_destroy(w.new_offer);
    w.new_offer = offer;
    w.new_type = NULL;
    wl_data_offer_add_listener(offer, &offer_listener, NULL);
}

static void on_clipboard(void *data, struct wl_data_device *device, struct wl_data_offer *offer)
{
    (void)data, (void)device;
    if (w.clipboard)
        wl_data_offer_destroy(w.clipboard);
    w.clipboard = offer;
    w.clipboard_type = offer ? w.new_type : NULL;
    if (offer == w.new_offer)
        w.new_offer = NULL;
}

static void on_drag_enter(void *data, struct wl_data_device *device, uint32_t serial,
                          struct wl_surface *surface, wl_fixed_t x, wl_fixed_t y,
                          struct wl_data_offer *offer)
{
    (void)data, (void)device, (void)serial, (void)surface, (void)x, (void)y, (void)offer;
}

static void on_drag_leave(void *data, struct wl_data_device *device)
{
    (void)data, (void)device;
    if (w.new_offer)
        wl_data_offer_destroy(w.new_offer);
    w.new_offer = NULL;
}

static void on_drag_motion(void *data, struct wl_data_device *device, uint32_t time, wl_fixed_t x,
                           wl_fixed_t y)
{
    (void)data, (void)device, (void)time, (void)x, (void)y;
}

static const struct wl_data_device_listener data_device_listener = {
    .data_offer = on_new_offer,
    .enter = on_drag_enter,
    .leave = on_drag_leave,
    .motion = on_drag_motion,
    .drop = on_drag_leave,
    .selection = on_clipboard,
};

static void end_paste(void)
{
    if (w.paste >= 0)
        close(w.paste);
    w.paste = -1;
    free(w.pasted);
    w.pasted = NULL;
    w.pasted_size = 0;
}

static void start_paste(void)
{
    int ends[2];
    end_paste();
    if (!w.clipboard || !w.clipboard_type || pipe(ends) != 0)
        return;
    for (int i = 0; i < 2; i++)
        fcntl(ends[i], F_SETFD, FD_CLOEXEC);
    fcntl(ends[0], F_SETFL, O_NONBLOCK);
    wl_data_offer_receive(w.clipboard, w.clipboard_type, ends[1]);
    wl_display_flush(w.display);
    close(ends[1]);
    w.paste = ends[0];
    w.pasted = malloc(MAX_PASTE + 1);
    if (!w.pasted)
        end_paste();
}

// The other program writes whenever it likes, so this is called for every bit.
static void continue_paste(void)
{
    ssize_t got = read(w.paste, w.pasted + w.pasted_size, MAX_PASTE - w.pasted_size);
    if (got < 0 && (errno == EAGAIN || errno == EINTR))
        return;
    if (got > 0) {
        w.pasted_size += (size_t)got;
        if (w.pasted_size < MAX_PASTE)
            return;
    }
    w.pasted[w.pasted_size] = 0;
    if (got >= 0 && w.pasted_size > 0)
        plat_event((Event){.type = EVENT_PASTE, .text = w.pasted});
    end_paste();
}

static void on_seat_capabilities(void *data, struct wl_seat *seat, uint32_t capabilities)
{
    (void)data;
    bool has_pointer = capabilities & WL_SEAT_CAPABILITY_POINTER;
    if (has_pointer && !w.pointer) {
        w.pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(w.pointer, &pointer_listener, NULL);
        if (w.gestures) {
            w.pinch = zwp_pointer_gestures_v1_get_pinch_gesture(w.gestures, w.pointer);
            zwp_pointer_gesture_pinch_v1_add_listener(w.pinch, &pinch_listener, NULL);
        }
    } else if (!has_pointer && w.pointer) {
        if (w.pinch)
            zwp_pointer_gesture_pinch_v1_destroy(w.pinch);
        w.pinch = NULL;
        wl_pointer_release(w.pointer);
        w.pointer = NULL;
        w.under = NULL;
        check_pointer();
    }

    bool has_keyboard = capabilities & WL_SEAT_CAPABILITY_KEYBOARD;
    if (has_keyboard && !w.keyboard) {
        w.keyboard = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(w.keyboard, &keyboard_listener, NULL);
    } else if (!has_keyboard && w.keyboard) {
        wl_keyboard_release(w.keyboard);
        w.keyboard = NULL;
        w.held = 0;
        plat_event((Event){.type = EVENT_KEY_RELEASE});
    }

    bool has_touch = capabilities & WL_SEAT_CAPABILITY_TOUCH;
    if (has_touch && !w.touch) {
        w.touch = wl_seat_get_touch(seat);
        wl_touch_add_listener(w.touch, &touch_listener, NULL);
    } else if (!has_touch && w.touch) {
        wl_touch_release(w.touch);
        w.touch = NULL;
        touch_cancel(plat_event);
        frame_touch_cancelled();
    }
}

static void on_seat_name(void *data, struct wl_seat *seat, const char *name)
{
    (void)data, (void)seat, (void)name;
}

static const struct wl_seat_listener seat_listener = {
    .capabilities = on_seat_capabilities,
    .name = on_seat_name,
};

static void on_global(void *data, struct wl_registry *registry, uint32_t name,
                      const char *interface, uint32_t version)
{
    (void)data;
    // Newer ones send more events, which would need listeners.
    if (!w.wm_base && strcmp(interface, xdg_wm_base_interface.name) == 0) {
        w.wm_base = wl_registry_bind(registry, name, &xdg_wm_base_interface,
                                     version < SHELL_VERSION ? version : SHELL_VERSION);
        return;
    }
#define BIND(field, type, needed)                                                         \
    if (!w.field && version >= needed && strcmp(interface, type##_interface.name) == 0) { \
        w.field = wl_registry_bind(registry, name, &type##_interface, needed);            \
        return;                                                                           \
    }
    BIND(compositor, wl_compositor, 3)
    BIND(subcompositor, wl_subcompositor, 1)
    BIND(shm, wl_shm, 1)
    BIND(decorations, zxdg_decoration_manager_v1, 1)
    BIND(scales, wp_fractional_scale_manager_v1, 1)
    BIND(viewporter, wp_viewporter, 1)
    BIND(cursors, wp_cursor_shape_manager_v1, 1)
    BIND(gestures, zwp_pointer_gestures_v1, 1)
    BIND(seat, wl_seat, SEAT_VERSION)
    BIND(data_manager, wl_data_device_manager, 1)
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
    w.width = w.free_width = plat.app->width;
    w.height = w.free_height = plat.app->height;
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
    if (w.decorations) {
        w.decoration =
            zxdg_decoration_manager_v1_get_toplevel_decoration(w.decorations, w.toplevel);
        zxdg_toplevel_decoration_v1_add_listener(w.decoration, &decoration_listener, NULL);
        zxdg_toplevel_decoration_v1_set_mode(w.decoration,
                                             ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
    } else {
        w.draw_own_frame = true;
    }

    wl_seat_add_listener(w.seat, &seat_listener, NULL);
    if (w.data_manager) {
        w.data_device = wl_data_device_manager_get_data_device(w.data_manager, w.seat);
        wl_data_device_add_listener(w.data_device, &data_device_listener, NULL);
    }

    // Asks for the first configure; nothing may be drawn before it arrives.
    wl_surface_commit(w.surface);
}

static void read_settings(void)
{
    GnomeSettings settings;
    if (!gnome_settings_read(&settings))
        return;
    w.settings = -1;
    if (settings.buttons[0])
        frame_set_buttons(settings.buttons);
    if (settings.cursor_theme[0])
        cursor_set_theme(settings.cursor_theme, settings.cursor_size);
    plat.dirty = plat.dirty || frame_changed();
}

// Sleeps until something happens, then handles it. Returns false if the
// connection to the compositor is gone.
static bool wait_events(void)
{
    if (wl_display_prepare_read(w.display) != 0)
        return wl_display_dispatch_pending(w.display) >= 0; // already had some

    int timeout = repeat_key();
    if (plat.dirty && w.configured && !w.frame) {
        uint64_t now = plat_now_ns();
        int left = now < w.next_frame ? (int)((w.next_frame - now) / 1000000) + 1 : 0;
        timeout = timeout < 0 || left < timeout ? left : timeout;
    }
    int limit = plat_wait_limit();
    if (limit >= 0 && (timeout < 0 || limit < timeout))
        timeout = limit;
    if (should_draw()) {
        wl_display_cancel_read(w.display);
        return true; // the repeated key needs a new frame
    }

    struct pollfd fds[5] = {
        {.fd = wl_display_get_fd(w.display), .events = POLLIN},
        {.fd = gpu.state == GPU_LOADING ? gpu.wake[0] : -1, .events = POLLIN},
        {.fd = w.wake[0], .events = POLLIN},
        {.fd = w.paste, .events = POLLIN},
        {.fd = w.settings, .events = POLLIN},
    };
    if (wl_display_flush(w.display) < 0 && errno == EAGAIN)
        fds[0].events |= POLLOUT; // the rest is flushed next time around

    int ready = poll(fds, 5, timeout);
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
    if (ready > 0 && fds[2].revents) {
        char drain[64];
        while (read(w.wake[0], drain, sizeof drain) > 0)
            ;
    }
    if (ready > 0 && fds[3].revents)
        continue_paste();
    if (ready > 0 && fds[4].revents)
        read_settings();
    return wl_display_dispatch_pending(w.display) >= 0;
}

static void poke(void)
{
    // If the pipe is full, poll() is going to wake up anyway.
    if (write(w.wake[1], "", 1) < 0)
        return;
}

static void destroy_globals(void)
{
#define DESTROY(object, destroy)                                                          \
    if (object)                                                                           \
        destroy(object);
    DESTROY(w.new_offer, wl_data_offer_destroy)
    DESTROY(w.clipboard, wl_data_offer_destroy)
    DESTROY(w.data_device, wl_data_device_destroy)
    DESTROY(w.data_manager, wl_data_device_manager_destroy)
    DESTROY(w.pinch, zwp_pointer_gesture_pinch_v1_destroy)
    DESTROY(w.gestures, zwp_pointer_gestures_v1_destroy)
    DESTROY(w.pointer, wl_pointer_release)
    DESTROY(w.keyboard, wl_keyboard_release)
    DESTROY(w.touch, wl_touch_release)
    DESTROY(w.cursors, wp_cursor_shape_manager_v1_destroy)
    DESTROY(w.viewporter, wp_viewporter_destroy)
    DESTROY(w.scales, wp_fractional_scale_manager_v1_destroy)
    DESTROY(w.decorations, zxdg_decoration_manager_v1_destroy)
    DESTROY(w.wm_base, xdg_wm_base_destroy)
    DESTROY(w.seat, wl_seat_destroy)
    DESTROY(w.shm, wl_shm_destroy)
    DESTROY(w.subcompositor, wl_subcompositor_destroy)
    DESTROY(w.compositor, wl_compositor_destroy)
    DESTROY(w.registry, wl_registry_destroy)
}

bool wayland_run(int *exit_code)
{
    w.paste = w.settings = -1;
    w.display = wl_display_connect(NULL);
    if (!w.display)
        return false;
    w.registry = wl_display_get_registry(w.display);
    wl_registry_add_listener(w.registry, &registry_listener, NULL);
    if (wl_display_roundtrip(w.display) < 0 || !w.compositor || !w.shm || !w.wm_base ||
        !(w.decorations || w.subcompositor) || !w.scales || !w.viewporter || !w.seat ||
        pipe(w.wake) != 0) {
        destroy_globals();
        wl_display_disconnect(w.display);
        return false;
    }

    for (int i = 0; i < 2; i++)
        fcntl(w.wake[i], F_SETFL, O_NONBLOCK);
    plat_set_poke(poke);

    cursor_init(w.cursors, w.compositor, w.shm);
    create_window();
    if (w.draw_own_frame)
        w.settings = gnome_settings_start();
    wl_display_flush(w.display); // let the compositor work while we continue
    if (!plat.app->cpu_only)
        gpu_start();
    if (!shm_init(&w.frames, w.display, w.shm, w.surface, false))
        fail("could not set up window buffers");

    while (!plat.quit) {
        check_pointer();
        plat_check_wake();
        if (plat.paste) {
            plat.paste = false;
            start_paste();
        }
        if (should_draw()) {
            draw_frame();
        } else if (!wait_events()) {
            fail("lost the connection to the compositor");
        }
    }

    plat_set_poke(NULL);
    end_paste();
    if (w.settings >= 0)
        gnome_settings_stop();
    wayland_text_close();
    close(w.wake[0]);
    close(w.wake[1]);

    // Take the window away first: if the GPU is still loading, we have to wait.
    if (w.frame)
        wl_callback_destroy(w.frame);
    if (w.decoration)
        zxdg_toplevel_decoration_v1_destroy(w.decoration);
    xdg_toplevel_destroy(w.toplevel);
    xdg_surface_destroy(w.xdg_surface);
    wl_display_flush(w.display);

    if (gpu.state != GPU_ACTIVE)
        shm_shutdown(&w.frames);
    gpu_shutdown();
    frame_close();
    cursor_shutdown();
    last_frame_free(&w.last);
    wp_fractional_scale_v1_destroy(w.fractional_scale);
    wp_viewport_destroy(w.viewport);
    wl_surface_destroy(w.surface);
    destroy_globals();
    wl_display_disconnect(w.display);
    *exit_code = w.failed ? EXIT_FAILURE : EXIT_SUCCESS;
    return true;
}
