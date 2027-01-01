// The mouse cursor on Wayland. The compositor draws it if it can. Otherwise, as in GNOME before
// version 48, the pictures come from the cursor theme.
#ifndef POINTER_CURSOR_H
#define POINTER_CURSOR_H

#include <stdint.h>

struct wl_compositor;
struct wl_pointer;
struct wl_shm;
struct wp_cursor_shape_manager_v1;

// These belong to the caller and must outlive the cursor. shapes: NULL if there are none.
void cursor_init(struct wp_cursor_shape_manager_v1 *shapes, struct wl_compositor *compositor,
                 struct wl_shm *shm);
// Only matters without shapes. Until this is called, the theme comes from the environment.
void cursor_set_theme(const char *name, int size);
// serial: of the event with which the pointer came to one of our surfaces. shape: one of
// enum wp_cursor_shape_device_v1_shape. scale: in 120ths.
void cursor_show(struct wl_pointer *pointer, uint32_t serial, uint32_t shape, int scale);
void cursor_shutdown(void);

#endif
