// The title bar and the shadow of a Wayland window, for compositors that draw none, such as
// that of GNOME. They are surfaces of their own around that of the window, so neither the app
// nor the renderers know about them. All positions are in logical units.
#ifndef WAYLAND_FRAME_H
#define WAYLAND_FRAME_H

#include <stdbool.h>
#include <stdint.h>

struct wl_compositor;
struct wl_display;
struct wl_seat;
struct wl_shm;
struct wl_subcompositor;
struct wl_surface;
struct wp_viewporter;
struct xdg_surface;
struct xdg_toplevel;

typedef struct {
    struct wl_display *display;
    struct wl_compositor *compositor;
    struct wl_subcompositor *subcompositor;
    struct wl_shm *shm;
    struct wp_viewporter *viewporter;
    struct wl_seat *seat;
    struct wl_surface *surface; // of the window
    struct xdg_surface *xdg_surface;
    struct xdg_toplevel *toplevel;
} FrameWindow;

// Edges, to be combined. The numbers are those of enum xdg_toplevel_resize_edge.
enum { EDGE_TOP = 1, EDGE_BOTTOM = 2, EDGE_LEFT = 4, EDGE_RIGHT = 8 };

typedef struct {
    bool active, maximized, fullscreen;
    int tiled; // edges that are not free
    bool no_minimize, no_maximize, no_menu; // what the compositor cannot do
} FrameState;

// Everything in `window` must stay until frame_close.
bool frame_open(const FrameWindow *window);
bool frame_is_open(void);
void frame_close(void); // does nothing if it is not open

void frame_set_state(const FrameState *state);
// Which buttons there are and where, as GNOME writes it: "close:minimize,maximize".
void frame_set_buttons(const char *layout);

int frame_height(void); // of the title bar, or 0 if none is shown
// Makes the frame fit a window of this size. Call it before each commit of the window's own
// surface, which is when it shows. scale: in 120ths. Returns false on failure.
bool frame_draw(int width, int height, int scale);
bool frame_changed(void); // whether the above has something to do

bool frame_owns(const struct wl_surface *surface);
// Turns a position on one of the surfaces of the frame into one in the window: those on the
// title bar are above it, so y is negative. Does nothing if it is not on one of them.
void frame_locate(const struct wl_surface *surface, float *x, float *y);

// Input on the frame, with positions in the window. serial and time are those of the event.
// Where it says so, they return whether the compositor has taken over, to move or resize the
// window. Then the button or the finger may never be lifted as far as we know.
bool frame_pointer(float x, float y); // taken?
void frame_pointer_left(void);
bool frame_pressed(uint32_t serial, uint32_t time); // taken?
void frame_released(void);
void frame_menu(uint32_t serial); // the second mouse button was pressed
uint32_t frame_cursor(void);      // for cursor_show
// The same for a finger. One at a time is enough; others are ignored.
void frame_touch_down(int32_t finger, uint32_t serial, uint32_t time, float x, float y);
void frame_touch_moved(int32_t finger, float x, float y);
void frame_touch_up(int32_t finger);
void frame_touch_cancelled(void);

#endif
