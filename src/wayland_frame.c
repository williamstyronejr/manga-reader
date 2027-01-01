#include "wayland_frame.h"

#include "cursor-shape-v1.h"
#include "platform_internal.h"
#include "render_cpu.h"
#include "text.h"
#include "theme.h"
#include "viewporter.h"
#include "wayland_shm.h"
#include "xdg-shell.h"

#include <math.h>
#include <string.h>

#include <wayland-client.h>

enum {
    BAR = 38,        // height of the title bar
    BUTTON = 24,     // width of the circle behind one
    BUTTON_STEP = 36, // from one button to the next
    ROUND = 12,      // radius of the upper corners
    SHADOW = 36,     // width, the same on each side
    TILE = SHADOW + ROUND, // size of the corners of the shadow
    GRIP = 10,       // how far outside the window its edges can be taken
    CORNER = 24,     // how far from the corner that resizes in two directions
    DRAG = 4,        // the pointer has to move as far for the window to follow
    FINGER_DRAG = 10,
    DOUBLE_CLICK_MS = 400,
};

typedef enum { NOTHING, MINIMIZE, MAXIMIZE, CLOSE } Button;
enum { MAX_BUTTONS = 3 };

// Something that touches the frame: the mouse, or a finger.
typedef struct {
    bool here;
    float x, y;  // from the upper left corner of the title bar
    Button pressed;
    bool may_move; // pressed on the bar, but not moved yet
    float from_x, from_y;
    uint32_t serial, clicked_at;
    bool clicked; // at clicked_at, so another one soon is a double click
} Hand;

typedef struct {
    struct wl_surface *surface;
    struct wl_subsurface *subsurface;
    struct wp_viewport *viewport;
} Part;

static struct {
    bool open;
    FrameWindow window;
    FrameState state;
    Button left[MAX_BUTTONS], right[MAX_BUTTONS]; // from the edge towards the middle
    Part bar, shadow[9]; // the shadow in rows from the upper left; there is none in the middle
    ShmFrames bar_frames, shadow_frames;
    bool shadow_shown[9];
    Hand mouse, finger;
    int32_t finger_id;

    // What is on screen.
    bool drawn, bar_shown, incomplete;
    int width, height, scale;
    FrameState shown;
    Button hovered, held;
    Theme theme;
} f;

// ---------------------------------------------------------------- Setup

static bool part_open(Part *part, bool above)
{
    part->surface = wl_compositor_create_surface(f.window.compositor);
    part->subsurface = wl_subcompositor_get_subsurface(f.window.subcompositor, part->surface,
                                                       f.window.surface);
    part->viewport = wp_viewporter_get_viewport(f.window.viewporter, part->surface);
    if (!above)
        wl_subsurface_place_below(part->subsurface, f.window.surface);
    return part->surface && part->subsurface && part->viewport;
}

static void part_close(Part *part)
{
    if (part->viewport)
        wp_viewport_destroy(part->viewport);
    if (part->subsurface)
        wl_subsurface_destroy(part->subsurface);
    if (part->surface)
        wl_surface_destroy(part->surface);
    *part = (Part){0};
}

// The shadow is drawn once, for a window that is as small as possible. The four corners are
// shown as they are, and what is between them is stretched. Below it is a fainter one for
// when the window is not active.
static bool draw_shadow(void)
{
    enum { SIZE = 2 * TILE + 1 };
    int stride;
    uint32_t *pixels = shm_acquire(&f.shadow_frames, SIZE, SIZE * 2, &stride);
    if (!pixels)
        return false;
    for (int y = 0; y < SIZE * 2; y++) {
        for (int x = 0; x < SIZE; x++) {
            // How far outside of the window this is. Only its upper corners are round.
            bool active = y < SIZE;
            float dx = fabsf((float)x - TILE), dy = (float)(y % SIZE) - TILE;
            float radius = dy < 0 ? ROUND : 1, straight = ROUND - radius;
            float away = hypotf(fmaxf(dx - straight, 0), fmaxf(fabsf(dy) - straight, 0)) - radius;
            float near = 1 - away / (SHADOW - 1); // 1 at the window, 0 where the shadow ends
            near = near < 0 ? 0 : near > 1 ? 1 : near;
            float dark = (active ? 0.42f : 0.26f) * near * near * near;
            if (away < 1.5f) // a line that sets it off from what is as dark
                dark += 0.16f;
            pixels[y * stride + x] = (uint32_t)(dark * 255 + 0.5f) << 24;
        }
    }
    return true;
}

bool frame_open(const FrameWindow *window)
{
    f.window = *window;
    f.open = true;
    f.drawn = f.bar_shown = false;
    memset(f.shadow_shown, 0, sizeof f.shadow_shown);
    bool ok = true;
    for (int i = 0; i < 9; i++)
        if (i != 4)
            ok = part_open(&f.shadow[i], false) && ok;
    ok = part_open(&f.bar, true) && ok;
    ok = shm_init(&f.bar_frames, window->display, window->shm, f.bar.surface, true) && ok;
    ok = shm_init(&f.shadow_frames, window->display, window->shm, NULL, true) && ok;
    if (!f.left[0] && !f.right[0])
        frame_set_buttons(":minimize,maximize,close");
    return ok && draw_shadow();
}

bool frame_is_open(void)
{
    return f.open;
}

void frame_close(void)
{
    if (!f.open)
        return;
    part_close(&f.bar);
    for (int i = 0; i < 9; i++)
        part_close(&f.shadow[i]);
    shm_shutdown(&f.bar_frames);
    shm_shutdown(&f.shadow_frames);
    f.mouse = f.finger = (Hand){0};
    f.open = false;
}

void frame_set_state(const FrameState *state)
{
    f.state = *state;
}

static int read_buttons(const char *text, size_t length, Button *buttons)
{
    static const char *const names[] = {
        [MINIMIZE] = "minimize", [MAXIMIZE] = "maximize", [CLOSE] = "close"};
    int count = 0;
    memset(buttons, 0, MAX_BUTTONS * sizeof *buttons);
    for (const char *end = text + length; text < end;) {
        size_t size = strcspn(text, ",:");
        for (int i = MINIMIZE; i <= CLOSE; i++)
            if (strlen(names[i]) == size && memcmp(names[i], text, size) == 0 &&
                count < MAX_BUTTONS)
                buttons[count++] = (Button)i;
        text += size + 1;
    }
    return count;
}

void frame_set_buttons(const char *layout)
{
    size_t middle = strcspn(layout, ":");
    read_buttons(layout, middle, f.left);
    const char *right = layout[middle] ? layout + middle + 1 : "";
    int count = read_buttons(right, strlen(right), f.right);
    for (int i = 0; i < count / 2; i++) { // the last one is at the edge
        Button button = f.right[i];
        f.right[i] = f.right[count - 1 - i];
        f.right[count - 1 - i] = button;
    }
    f.drawn = false;
}

int frame_height(void)
{
    return f.open && !f.state.fullscreen ? BAR : 0;
}

// ---------------------------------------------------------------- Buttons

static bool can_do(Button button)
{
    return button != NOTHING && !(button == MINIMIZE && f.state.no_minimize) &&
           !(button == MAXIMIZE && f.state.no_maximize);
}

// Goes through the buttons that are shown. index starts at 0; x is the middle of it.
static Button next_button(int *index, float *x)
{
    while (*index < 2 * MAX_BUTTONS) {
        int i = (*index)++;
        bool right = i >= MAX_BUTTONS;
        const Button *side = right ? f.right : f.left;
        int place = 0;
        for (int k = 0; k < i % MAX_BUTTONS; k++)
            place += can_do(side[k]);
        if (!can_do(side[i % MAX_BUTTONS]))
            continue;
        *x = BAR / 2.0f + (float)(place * BUTTON_STEP);
        if (right)
            *x = (float)f.width - *x;
        return side[i % MAX_BUTTONS];
    }
    return NOTHING;
}

static Button button_at(float x, float y)
{
    float middle;
    int index = 0;
    for (Button button; (button = next_button(&index, &middle)) != NOTHING;)
        // Also next to the circle, up to the edge of the screen if maximized.
        if (y < BAR && fabsf(x - middle) <= BUTTON_STEP / 2.0f)
            return button;
    return NOTHING;
}

static void toggle_maximized(void)
{
    if (f.state.no_maximize)
        return;
    if (f.state.maximized)
        xdg_toplevel_unset_maximized(f.window.toplevel);
    else
        xdg_toplevel_set_maximized(f.window.toplevel);
}

static void do_button(Button button)
{
    if (button == MINIMIZE)
        xdg_toplevel_set_minimized(f.window.toplevel);
    else if (button == MAXIMIZE)
        toggle_maximized();
    else if (button == CLOSE)
        plat_quit();
}

// ---------------------------------------------------------------- Drawing

static void line(uint32_t *pixels, int stride, int height, float x0, float y0, float x1, float y1,
                 float width, uint32_t color)
{
    float around = width / 2 + 1, dx = x1 - x0, dy = y1 - y0;
    float length = dx * dx + dy * dy;
    int left = (int)(fminf(x0, x1) - around), right = (int)(fmaxf(x0, x1) + around) + 1;
    int top = (int)(fminf(y0, y1) - around), bottom = (int)(fmaxf(y0, y1) + around) + 1;
    for (int y = top < 0 ? 0 : top; y < bottom && y < height; y++) {
        for (int x = left < 0 ? 0 : left; x < right && x < stride; x++) {
            float px = (float)x + 0.5f - x0, py = (float)y + 0.5f - y0;
            float along = length > 0 ? (px * dx + py * dy) / length : 0;
            along = along < 0 ? 0 : along > 1 ? 1 : along;
            float cover = width / 2 + 0.5f - hypotf(px - along * dx, py - along * dy);
            if (cover > 0)
                pixels[y * stride + x] =
                    theme_mix(pixels[y * stride + x], color, (int)(fminf(cover, 1) * 1000));
        }
    }
}

static void draw_icon(uint32_t *pixels, int stride, int height, Button button, float x, float y,
                      float s, uint32_t color)
{
    float width = 1.4f * s;
    bool whole = button != CLOSE; // straight lines are sharp if they fill whole pixels
    if (whole) {
        width = fmaxf(roundf(width), 1);
        float middle = fmodf(width, 2) / 2;
        x = floorf(x) + middle;
        y = floorf(y) + middle;
    }
#define AT(v) (whole ? roundf((v) * s) : (v) * s)
#define LINE(ax, ay, bx, by)                                                              \
    line(pixels, stride, height, x + AT(ax), y + AT(ay), x + AT(bx), y + AT(by), width, color)
    if (button == CLOSE) {
        LINE(-4, -4, 4, 4);
        LINE(-4, 4, 4, -4);
    } else if (button == MINIMIZE) {
        LINE(-4, 4, 4, 4);
    } else {
        // When maximized, two windows, one behind the other.
        float right = f.state.maximized ? 1 : 4, top = f.state.maximized ? -1 : -4;
        LINE(-4, top, right, top);
        LINE(right, top, right, 4);
        LINE(right, 4, -4, 4);
        LINE(-4, 4, -4, top);
        if (f.state.maximized) {
            LINE(-2, -4, 4, -4);
            LINE(4, -4, 4, 2);
        }
    }
#undef LINE
#undef AT
}

// Makes the upper corners round, of pixels that are all solid.
static void round_corners(uint32_t *pixels, int stride, float radius)
{
    int size = (int)ceilf(radius);
    for (int y = 0; y < size; y++) {
        for (int x = 0; x < size && x < stride; x++) {
            float away = hypotf(radius - (float)x - 0.5f, radius - (float)y - 0.5f);
            float cover = radius + 0.5f - away;
            if (cover >= 1)
                continue;
            uint32_t alpha = cover > 0 ? (uint32_t)(cover * 256) : 0;
            uint32_t *both[] = {&pixels[y * stride + x], &pixels[y * stride + stride - 1 - x]};
            for (int i = 0; i < 2; i++) {
                uint32_t rb = ((*both[i] & 0xFF00FF) * alpha >> 8) & 0xFF00FF;
                uint32_t ag = ((*both[i] >> 8 & 0xFF00FF) * alpha) & 0xFF00FF00;
                *both[i] = ag | rb;
            }
        }
    }
}

static bool has_corners(void)
{
    return !f.state.maximized && !f.state.tiled;
}

static bool draw_bar(Button hovered, Button held)
{
    static DrawList list;
    float s = (float)f.scale / 120;
    int stride, width = (f.width * f.scale + 60) / 120, height = (BAR * f.scale + 60) / 120;
    uint32_t *pixels = shm_acquire(&f.bar_frames, width, height, &stride);
    if (!pixels)
        return false;

    bool active = f.state.active;
    list.width = width;
    list.height = height;
    list.scale = s;
    list.background = theme.sidebar;
    list.count = 0;
    draw_quad(&list, (Quad){.y = (float)height - roundf(s), .w = (float)width, .h = roundf(s),
                            .color = theme_mix(theme.sidebar, theme.text, 90)});

    float x, room_left = 0, room_right = 0;
    int index = 0;
    for (Button button; (button = next_button(&index, &x)) != NOTHING;) {
        float beside = BUTTON_STEP / 2.0f + 6;
        if (x < (float)f.width / 2)
            room_left = fmaxf(room_left, x + beside);
        else
            room_right = fmaxf(room_right, (float)f.width - x + beside);
        bool lit = button == hovered && (held == NOTHING || held == button);
        if (lit || active)
            draw_quad(&list, (Quad){.x = (x - BUTTON / 2.0f) * s, .y = (BAR - BUTTON) / 2.0f * s,
                                    .w = BUTTON * s, .h = BUTTON * s, .radius = BUTTON / 2.0f * s,
                                    .color = theme_mix(theme.sidebar, theme.text,
                                                       lit && held ? 240 : lit ? 160 : 80)});
    }

    // In the middle of the window, unless the buttons are in the way.
    float size = 14 * s, room = fmaxf(room_left, room_right);
    float text = text_width(plat.app->title, size), full = (float)width - 2 * room * s;
    if (full > 20 * s) {
        // Should the letters find no room, this asks for a frame in which they do.
        bool dirty = plat.dirty;
        plat.dirty = false;
        text_draw(&list, plat.app->title, ((float)width - fminf(text, full)) / 2,
                  BAR / 2.0f * s + size * 0.36f, size,
                  active ? theme.text_normal : theme.text_faint, full);
        f.incomplete = plat.dirty;
        plat.dirty = plat.dirty || dirty;
    }
    cpu_render(&list, pixels, stride);

    index = 0;
    for (Button button; (button = next_button(&index, &x)) != NOTHING;)
        draw_icon(pixels, stride, height, button, x * s, BAR / 2.0f * s, s,
                  active || button == hovered ? theme.text : theme.text_faint);
    for (int i = 0; i < stride * height; i++)
        pixels[i] |= 0xFF000000;
    if (has_corners())
        round_corners(pixels, stride, ROUND * s);

    wp_viewport_set_destination(f.bar.viewport, f.width, BAR);
    wl_subsurface_set_position(f.bar.subsurface, 0, -BAR);
    shm_commit(&f.bar_frames);
    return true;
}

// Where a part of the shadow is, seen from the upper left corner of the title bar.
static void shadow_place(int part, int *x, int *y, int *w, int *h)
{
    int total = f.height + BAR, column = part % 3, row = part / 3;
    *x = column == 0 ? -SHADOW : column == 1 ? ROUND : f.width - ROUND;
    *w = column == 1 ? f.width - 2 * ROUND : TILE;
    *y = row == 0 ? -SHADOW : row == 1 ? ROUND : total - ROUND;
    *h = row == 1 ? total - 2 * ROUND : TILE;
}

static void hide(Part *part)
{
    wl_surface_attach(part->surface, NULL, 0, 0);
    wl_surface_commit(part->surface);
}

static void place_shadow(void)
{
    for (int i = 0; i < 9; i++) {
        int x, y, w, h, column = i % 3, row = i / 3;
        int edges = (column == 0 ? EDGE_LEFT : column == 2 ? EDGE_RIGHT : 0) |
                    (row == 0 ? EDGE_TOP : row == 2 ? EDGE_BOTTOM : 0);
        if (i == 4)
            continue;
        shadow_place(i, &x, &y, &w, &h);
        Part *part = &f.shadow[i];
        if (f.state.maximized || f.state.fullscreen || f.state.tiled & edges || w <= 0 || h <= 0) {
            if (f.shadow_shown[i])
                hide(part);
            f.shadow_shown[i] = false;
            continue;
        }
        f.shadow_shown[i] = true;
        int from_x = column == 0 ? 0 : column == 1 ? TILE : TILE + 1;
        int from_y = (row == 0 ? 0 : row == 1 ? TILE : TILE + 1) +
                     (f.state.active ? 0 : 2 * TILE + 1);
        wp_viewport_set_source(part->viewport, wl_fixed_from_int(from_x),
                               wl_fixed_from_int(from_y),
                               wl_fixed_from_int(column == 1 ? 1 : TILE),
                               wl_fixed_from_int(row == 1 ? 1 : TILE));
        wp_viewport_set_destination(part->viewport, w, h);
        wl_subsurface_set_position(part->subsurface, x, y - BAR);

        struct wl_region *region = wl_compositor_create_region(f.window.compositor);
        int left = column == 0 ? SHADOW - GRIP : 0, top = row == 0 ? SHADOW - GRIP : 0;
        int right = column == 2 ? ROUND + GRIP : w, bottom = row == 2 ? ROUND + GRIP : h;
        wl_region_add(region, left, top, right - left, bottom - top);
        wl_surface_set_input_region(part->surface, region);
        wl_region_destroy(region);

        wl_surface_attach(part->surface, shm_buffer(&f.shadow_frames), 0, 0);
        wl_surface_damage(part->surface, 0, 0, INT32_MAX, INT32_MAX);
        wl_surface_commit(part->surface);
    }
}

static bool is_on_bar(const Hand *hand)
{
    return hand->here && hand->x >= 0 && hand->x < (float)f.width && hand->y >= 0 &&
           hand->y < BAR;
}

static Button hovered_button(void)
{
    const Hand *hand = f.finger.pressed ? &f.finger : &f.mouse;
    return is_on_bar(hand) ? button_at(hand->x, hand->y) : NOTHING;
}

static Button held_button(void)
{
    return f.finger.pressed ? f.finger.pressed : f.mouse.pressed;
}

static bool same_state(void)
{
    const FrameState *a = &f.state, *b = &f.shown;
    return a->active == b->active && a->maximized == b->maximized &&
           a->fullscreen == b->fullscreen && a->tiled == b->tiled &&
           a->no_minimize == b->no_minimize && a->no_maximize == b->no_maximize;
}

bool frame_changed(void)
{
    return f.open && (!f.drawn || f.incomplete || !same_state() ||
                      hovered_button() != f.hovered || held_button() != f.held ||
                      theme.sidebar != f.theme.sidebar || theme.text != f.theme.text ||
                      theme.text_normal != f.theme.text_normal ||
                      theme.text_faint != f.theme.text_faint);
}

bool frame_draw(int width, int height, int scale)
{
    if (!f.open)
        return true;
    bool resized = width != f.width || height != f.height;
    if (!resized && scale == f.scale && !frame_changed())
        return true;
    bool bar_same = width == f.width && scale == f.scale && !frame_changed();
    bool place = !f.drawn || resized || !same_state();
    f.width = width;
    f.height = height;
    f.scale = scale;
    f.hovered = hovered_button();
    f.held = held_button();
    f.shown = f.state;
    f.theme = theme;
    f.drawn = true;
    f.incomplete = false;
    if (place) {
        place_shadow();
        xdg_surface_set_window_geometry(f.window.xdg_surface, 0, -frame_height(), width,
                                        height + frame_height());
    }
    if (frame_height() == 0) {
        if (f.bar_shown)
            hide(&f.bar);
        f.bar_shown = false;
        return true;
    }
    if (bar_same && f.bar_shown)
        return true;
    f.bar_shown = true;
    return draw_bar(f.hovered, f.held);
}

// ---------------------------------------------------------------- Input

bool frame_owns(const struct wl_surface *surface)
{
    if (!f.open || !surface)
        return false;
    for (int i = 0; i < 9; i++)
        if (f.shadow[i].surface == surface)
            return true;
    return f.bar.surface == surface;
}

void frame_locate(const struct wl_surface *surface, float *x, float *y)
{
    if (!frame_owns(surface))
        return;
    int left = 0, top = 0, w, h;
    for (int i = 0; i < 9; i++)
        if (surface == f.shadow[i].surface)
            shadow_place(i, &left, &top, &w, &h);
    *x += (float)left;
    *y += (float)(top - BAR);
}

static int edges_at(const Hand *hand)
{
    float w = (float)f.width, h = (float)(f.height + BAR), x = hand->x, y = hand->y;
    int edges = 0;
    if (!hand->here || (x >= 0 && x < w && y >= 0 && y < h))
        return 0;
    // Near a corner, both of its edges.
    if (x < CORNER)
        edges |= EDGE_LEFT;
    else if (x >= w - CORNER)
        edges |= EDGE_RIGHT;
    if (y < CORNER)
        edges |= EDGE_TOP;
    else if (y >= h - CORNER)
        edges |= EDGE_BOTTOM;
    return edges & ~f.state.tiled;
}

static void hand_place(Hand *hand, float x, float y)
{
    hand->here = true;
    hand->x = x;
    hand->y = y + BAR;
}

static bool hand_moved(Hand *hand, float enough) // returns whether the compositor has it now
{
    if (!hand->may_move || hypotf(hand->x - hand->from_x, hand->y - hand->from_y) < enough)
        return false;
    hand->may_move = hand->clicked = false;
    xdg_toplevel_move(f.window.toplevel, f.window.seat, hand->serial);
    return true;
}

static bool hand_pressed(Hand *hand, uint32_t serial, uint32_t time) // returns the same
{
    int edges = edges_at(hand);
    hand->serial = serial;
    if (edges) {
        xdg_toplevel_resize(f.window.toplevel, f.window.seat, serial, (uint32_t)edges);
        return true;
    }
    if (!is_on_bar(hand))
        return false;
    hand->pressed = button_at(hand->x, hand->y);
    if (hand->pressed) {
        hand->clicked = false;
    } else if (hand->clicked && time - hand->clicked_at < DOUBLE_CLICK_MS) {
        hand->clicked = false;
        toggle_maximized();
    } else {
        hand->clicked = hand->may_move = true;
        hand->clicked_at = time;
        hand->from_x = hand->x;
        hand->from_y = hand->y;
    }
    return false;
}

static void hand_released(Hand *hand)
{
    Button pressed = hand->pressed;
    hand->pressed = NOTHING;
    hand->may_move = false;
    if (pressed && is_on_bar(hand) && button_at(hand->x, hand->y) == pressed)
        do_button(pressed);
}

static void hand_left(Hand *hand)
{
    hand->here = hand->may_move = false;
    hand->pressed = NOTHING;
}

bool frame_pointer(float x, float y)
{
    hand_place(&f.mouse, x, y);
    return hand_moved(&f.mouse, DRAG);
}

void frame_pointer_left(void)
{
    hand_left(&f.mouse);
}

bool frame_pressed(uint32_t serial, uint32_t time)
{
    return hand_pressed(&f.mouse, serial, time);
}

void frame_released(void)
{
    hand_released(&f.mouse);
}

void frame_menu(uint32_t serial)
{
    if (is_on_bar(&f.mouse) && !f.state.no_menu)
        xdg_toplevel_show_window_menu(f.window.toplevel, f.window.seat, serial, (int)f.mouse.x,
                                      (int)f.mouse.y);
}

uint32_t frame_cursor(void)
{
    static const uint32_t shapes[] = {
        [EDGE_TOP] = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_N_RESIZE,
        [EDGE_BOTTOM] = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_S_RESIZE,
        [EDGE_LEFT] = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_W_RESIZE,
        [EDGE_RIGHT] = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_E_RESIZE,
        [EDGE_TOP | EDGE_LEFT] = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NW_RESIZE,
        [EDGE_TOP | EDGE_RIGHT] = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NE_RESIZE,
        [EDGE_BOTTOM | EDGE_LEFT] = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_SW_RESIZE,
        [EDGE_BOTTOM | EDGE_RIGHT] = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_SE_RESIZE,
    };
    int edges = edges_at(&f.mouse);
    return edges ? shapes[edges] : WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT;
}

void frame_touch_down(int32_t finger, uint32_t serial, uint32_t time, float x, float y)
{
    if (f.finger.here)
        return;
    f.finger_id = finger;
    hand_place(&f.finger, x, y);
    hand_pressed(&f.finger, serial, time);
}

void frame_touch_moved(int32_t finger, float x, float y)
{
    if (!f.finger.here || finger != f.finger_id)
        return;
    hand_place(&f.finger, x, y);
    hand_moved(&f.finger, FINGER_DRAG);
}

void frame_touch_up(int32_t finger)
{
    if (!f.finger.here || finger != f.finger_id)
        return;
    hand_released(&f.finger);
    hand_left(&f.finger);
}

void frame_touch_cancelled(void)
{
    hand_left(&f.finger);
}
