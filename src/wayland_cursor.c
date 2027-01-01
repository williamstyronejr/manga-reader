#include "wayland_cursor.h"

#include <dlfcn.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>

#include <wayland-client.h>
#include <wayland-cursor.h>

#include "cursor-shape-v1.h"

static struct {
    struct wp_cursor_shape_manager_v1 *shapes;
    struct wl_compositor *compositor;
    struct wl_shm *shm;

    // Only without shapes. Loaded at runtime: hardly anybody needs it.
    void *library;
    __typeof__(&wl_cursor_theme_load) load;
    __typeof__(&wl_cursor_theme_destroy) destroy;
    __typeof__(&wl_cursor_theme_get_cursor) get;
    __typeof__(&wl_cursor_image_get_buffer) buffer;
    struct wl_cursor_theme *theme;
    int theme_scale; // that it was loaded for
    char name[128];  // of the theme, or "" for the usual one
    int size;
    struct wl_surface *surface;
} c;

void cursor_init(struct wp_cursor_shape_manager_v1 *shapes, struct wl_compositor *compositor,
                 struct wl_shm *shm)
{
    c.shapes = shapes;
    c.compositor = compositor;
    c.shm = shm;
    const char *name = getenv("XCURSOR_THEME"), *size = getenv("XCURSOR_SIZE");
    cursor_set_theme(name ? name : "", size ? atoi(size) : 0);
}

static void forget_theme(void)
{
    if (c.theme)
        c.destroy(c.theme);
    c.theme = NULL;
}

void cursor_set_theme(const char *name, int size)
{
    forget_theme();
    snprintf(c.name, sizeof c.name, "%s", name);
    c.size = size > 0 && size <= 256 ? size : 24;
}

static bool load_theme(int scale)
{
    if (!c.library) {
        c.library = dlopen("libwayland-cursor.so.0", RTLD_LAZY | RTLD_LOCAL);
        if (!c.library)
            return false;
        *(void **)&c.load = dlsym(c.library, "wl_cursor_theme_load");
        *(void **)&c.destroy = dlsym(c.library, "wl_cursor_theme_destroy");
        *(void **)&c.get = dlsym(c.library, "wl_cursor_theme_get_cursor");
        *(void **)&c.buffer = dlsym(c.library, "wl_cursor_image_get_buffer");
    }
    if (!c.load || !c.destroy || !c.get || !c.buffer)
        return false;
    if (c.theme && c.theme_scale != scale)
        forget_theme();
    if (!c.theme)
        c.theme = c.load(c.name[0] ? c.name : NULL, c.size * scale, c.shm);
    c.theme_scale = scale;
    if (c.theme && !c.surface)
        c.surface = wl_compositor_create_surface(c.compositor);
    return c.theme && c.surface;
}

static struct wl_cursor *find(uint32_t shape)
{
    // The name of today, and the one that old themes have.
    static const char *const names[][2] = {
        [WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT] = {"default", "left_ptr"},
        [WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_N_RESIZE] = {"n-resize", "top_side"},
        [WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_S_RESIZE] = {"s-resize", "bottom_side"},
        [WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_W_RESIZE] = {"w-resize", "left_side"},
        [WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_E_RESIZE] = {"e-resize", "right_side"},
        [WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NW_RESIZE] = {"nw-resize", "top_left_corner"},
        [WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NE_RESIZE] = {"ne-resize", "top_right_corner"},
        [WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_SW_RESIZE] = {"sw-resize", "bottom_left_corner"},
        [WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_SE_RESIZE] = {"se-resize", "bottom_right_corner"},
    };
    struct wl_cursor *cursor = NULL;
    for (int i = 0; i < 2 && !cursor; i++)
        if (shape < sizeof names / sizeof *names && names[shape][i])
            cursor = c.get(c.theme, names[shape][i]);
    if (!cursor && shape != WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT)
        return find(WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT);
    return cursor;
}

void cursor_show(struct wl_pointer *pointer, uint32_t serial, uint32_t shape, int scale)
{
    if (c.shapes) {
        struct wp_cursor_shape_device_v1 *device =
            wp_cursor_shape_manager_v1_get_pointer(c.shapes, pointer);
        wp_cursor_shape_device_v1_set_shape(device, serial, shape);
        wp_cursor_shape_device_v1_destroy(device);
        return;
    }
    int whole = (scale + 119) / 120;
    if (!load_theme(whole))
        return;
    struct wl_cursor *cursor = find(shape);
    struct wl_buffer *buffer = cursor ? c.buffer(cursor->images[0]) : NULL;
    if (!buffer)
        return;
    const struct wl_cursor_image *image = cursor->images[0];
    // The size of a buffer must be a multiple of its scale, which themes do not promise.
    bool fits = image->width % (uint32_t)whole == 0 && image->height % (uint32_t)whole == 0;
    int used = fits ? whole : 1;
    wl_surface_set_buffer_scale(c.surface, used);
    wl_surface_attach(c.surface, buffer, 0, 0);
    wl_surface_damage(c.surface, 0, 0, INT32_MAX, INT32_MAX);
    wl_surface_commit(c.surface);
    wl_pointer_set_cursor(pointer, serial, c.surface, (int)image->hotspot_x / used,
                          (int)image->hotspot_y / used);
}

void cursor_shutdown(void)
{
    forget_theme();
    if (c.surface)
        wl_surface_destroy(c.surface);
    c.surface = NULL;
}
