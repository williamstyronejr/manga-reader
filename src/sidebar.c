#include "sidebar.h"
#include "text.h"
#include "ui.h"

#include <math.h>

// Logical units.
#define WIDE_WINDOW 1000.0f // from here on, the names are next to the icons
#define WIDE 184.0f
#define NARROW 68.0f
#define ICON 20.0f
#define EDGE 10.0f // around it, if it is made of glass

static const char *const names[] = {"Library", "Search", "Tags", "Settings"}; // by SidebarItem

static bool is_wide(const DrawList *list)
{
    if (theme.sidebar_size != SIDEBAR_AUTO)
        return theme.sidebar_size == SIDEBAR_WIDE;
    return (float)list->width >= WIDE_WINDOW * list->scale;
}

static float edge(const DrawList *list)
{
    return theme.glass ? roundf(EDGE * list->scale) : 0;
}

float sidebar_width(const DrawList *list)
{
    if (theme.sidebar_size == SIDEBAR_HIDDEN)
        return 0;
    return roundf((is_wide(list) ? WIDE : NARROW) * list->scale) + edge(list);
}

// Covers the height of the window. Glass floats at the edge, and there is nothing behind it
// but the background, so it shows a reflection of what is next to it.
static void draw_bar(DrawList *list, float w)
{
    Quad bar = {.w = w, .h = (float)list->height, .color = theme.sidebar};
    if (theme.glass) {
        bar.y = edge(list);
        bar.h -= 2 * bar.y;
        bar.radius = theme_radius(12 * list->scale);
    }
    ui_make_glass(&bar, 1);
    if (theme.glass)
        bar.u = theme.sidebar_right ? -1 : 1;
    draw_quad(list, bar);
}

// A rounded box, given in units of the icon.
static void box(DrawList *list, float x, float y, float dx, float dy, float w, float h,
                float radius, uint32_t color)
{
    float s = list->scale;
    draw_quad(list, (Quad){.x = x + dx * s, .y = y + dy * s, .w = w * s, .h = h * s,
                           .radius = radius * s, .color = color});
}

static void draw_icon(DrawList *list, SidebarItem item, float x, float y, uint32_t color)
{
    switch (item) {
    case SIDE_LIBRARY: // books on a shelf
        box(list, x, y, 2, 3, 4, 14, 1, color);
        box(list, x, y, 8, 3, 4, 14, 1, color);
        box(list, x, y, 14, 6, 4, 11, 1, color);
        break;
    case SIDE_SEARCH: // a magnifying glass
        for (int i = 0; i < 48; i++) { // dots that touch make a ring
            float angle = (float)i * 6.2832f / 48;
            box(list, x, y, 7 + 5 * cosf(angle), 7 + 5 * sinf(angle), 2, 2, 1, color);
        }
        for (int i = 0; i < 6; i++)
            box(list, x, y, 12 + (float)i * 0.8f, 12 + (float)i * 0.8f, 2.2f, 2.2f, 1.1f, color);
        break;
    case SIDE_TAGS: // a number sign
        box(list, x, y, 6, 2, 2, 16, 1, color);
        box(list, x, y, 12, 2, 2, 16, 1, color);
        box(list, x, y, 2, 6, 16, 2, 1, color);
        box(list, x, y, 2, 12, 16, 2, 1, color);
        break;
    case SIDE_SETTINGS: // sliders
        for (int i = 0; i < 3; i++) {
            float knob = i == 1 ? 4 : 11, line = 3 + 6 * (float)i;
            box(list, x, y, 2, line, knob - 2, 2, 1, color);
            box(list, x, y, knob + 6, line, 12 - knob, 2, 1, color);
            box(list, x, y, knob + 1, line - 1, 4, 4, 2, color);
        }
        break;
    default:
        break;
    }
}

int sidebar_draw(DrawList *list, SidebarItem current)
{
    float s = list->scale, w = sidebar_width(list) - edge(list);
    float shift = theme.sidebar_right ? 0 : edge(list); // it is drawn at 0 and moved after that
    bool wide = is_wide(list);
    int first = list->count;
    ui.pointer_x -= shift;
    draw_bar(list, w);
    if (wide)
        text_draw(list, "Manga Reader", 24 * s, 45 * s, 16 * s, theme.text, w - 32 * s);

    int clicked = -1;
    float pad = roundf((wide ? 12 : 6) * s), row = roundf((wide ? 42 : 58) * s);
    float y = roundf((wide ? 72 : 18) * s);
    for (int i = 0; i < SIDE_COUNT; i++, y += row + roundf(4 * s)) {
        bool hover = ui_hover(0, y, w, row), here = i == (int)current;
        uint32_t behind = theme.glass ? ui_opacity(theme.text, here ? 0.14f : 0.07f)
                          : here      ? theme.sidebar_selected : theme.sidebar_hover;
        if (here || hover)
            draw_quad(list, (Quad){.x = pad, .y = y, .w = w - 2 * pad, .h = row, .radius = theme_radius(9 * s),
                                   .color = behind});
        uint32_t color = here || hover ? theme.text : theme.text_normal;
        uint32_t icon = here ? theme.accent : color;
        if (wide) {
            draw_icon(list, (SidebarItem)i, pad + roundf(12 * s),
                      y + roundf((row - ICON * s) / 2), icon);
            text_draw(list, names[i], pad + 44 * s, ui_baseline(y, row, 14 * s), 14 * s, color,
                      w - 2 * pad - 50 * s);
        } else {
            float size = 11 * s, text_w = fminf(text_width(names[i], size), w - 2 * pad);
            draw_icon(list, (SidebarItem)i, roundf((w - ICON * s) / 2), y + roundf(9 * s), icon);
            text_draw(list, names[i], (w - text_w) / 2, y + 46 * s, size, color, text_w + 1);
        }
        if (ui_clicked(0, y, w, row))
            clicked = i;
    }
    ui.pointer_x += shift;
    for (int i = first; i < list->count; i++)
        list->quads[i].x += shift;
    return clicked;
}
