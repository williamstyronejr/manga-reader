#include "sidebar.h"
#include "ui.h"

#include <math.h>

// Logical units.
#define WIDE_WINDOW 1000.0f // from here on, the names are next to the icons
#define WIDE 200.0f
#define NARROW 68.0f
#define BELOW_BUTTONS 80.0f // the same, if those of the window are above it
#define ICON 20.0f
#define EDGE 10.0f // around it, if it is made of glass and floats
#define BEYOND 30.0f // how far glass that does not goes past the window, to hide its other edges

static const struct {
    const char *name;
    Icon icon;
} items[] = { // by SidebarItem
    {"Library", ICON_LIBRARY}, {"Search", ICON_SEARCH}, {"Tags", ICON_TAGS}, {"Settings", ICON_SETTINGS}};

static bool is_wide(const DrawList *list)
{
    if (theme.sidebar_size != SIDEBAR_AUTO)
        return theme.sidebar_size == SIDEBAR_WIDE;
    return (float)list->width >= WIDE_WINDOW * list->scale;
}

static float edge(const DrawList *list)
{
    return theme.glass && !list->full_bars ? roundf(EDGE * list->scale) : 0;
}

float sidebar_width(const DrawList *list)
{
    if (theme.sidebar_size == SIDEBAR_HIDDEN)
        return 0;
    float narrow = list->title_bar && !theme.sidebar_right ? BELOW_BUTTONS : NARROW;
    return roundf((is_wide(list) ? WIDE : narrow) * list->scale) + edge(list);
}

// How much lower everything on it is because of the title bar. The name in the wide one gets in
// line with the title next to it.
static float lower(const DrawList *list)
{
    if (!list->title_bar)
        return 0;
    return fmaxf((float)list->title_bar - roundf((is_wide(list) ? 20 : 12) * list->scale), 0);
}

// Covers the height of the window. Glass usually floats at the edge. There is nothing behind it
// but the background, so it shows a reflection of what is next to it.
static void draw_bar(DrawList *list, float w)
{
    Quad bar = {.w = w, .h = (float)list->height, .color = theme.sidebar};
    if (theme.glass && list->full_bars) {
        float beyond = roundf(BEYOND * list->scale);
        bar.x = theme.sidebar_right ? 0 : -beyond;
        bar.y = -beyond;
        bar.w += beyond;
        bar.h += 2 * beyond;
    } else if (theme.glass) {
        bar.y = edge(list);
        bar.h -= 2 * bar.y;
        bar.radius = theme_radius(12 * list->scale);
    }
    ui_make_glass(&bar, 1);
    if (theme.glass)
        bar.u = theme.sidebar_right ? -1 : 1;
    draw_quad(list, bar);
    if (theme.glass)
        return;
    float line = fmaxf(floorf(list->scale), 1); // along the screen
    draw_quad(list, (Quad){.x = theme.sidebar_right ? 0 : w - line, .w = line, .h = bar.h,
                           .color = ui_opacity(theme.text, 0.07f)});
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
        heading_draw(list, "Manga Reader", 24 * s, 46 * s + lower(list), 18 * s, theme.text,
                     w - 32 * s);

    int clicked = -1;
    float pad = roundf((wide ? 12 : 6) * s), row = roundf((wide ? 40 : 58) * s);
    float y = roundf((wide ? 72 : 18) * s) + lower(list);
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
            icon_draw(list, items[i].icon, pad + roundf(12 * s),
                      y + roundf((row - ICON * s) / 2), ICON * s, icon);
            text_draw(list, items[i].name, pad + 44 * s, ui_baseline(y, row, 14 * s), 14 * s, color,
                      w - 2 * pad - 50 * s);
        } else {
            float size = 11 * s, text_w = fminf(text_width(items[i].name, size), w - 2 * pad);
            icon_draw(list, items[i].icon, roundf((w - ICON * s) / 2), y + roundf(9 * s), ICON * s,
                      icon);
            text_draw(list, items[i].name, (w - text_w) / 2, y + 46 * s, size, color, text_w + 1);
        }
        if (ui_clicked(0, y, w, row))
            clicked = i;
    }
    ui.pointer_x += shift;
    for (int i = first; i < list->count; i++)
        list->quads[i].x += shift;
    return clicked;
}
