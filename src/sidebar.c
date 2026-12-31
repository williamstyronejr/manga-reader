#include "sidebar.h"
#include "text.h"
#include "ui.h"

#include <math.h>

// Logical units.
#define WIDE_WINDOW 1000.0f // from here on, the names are next to the icons
#define WIDE 184.0f
#define NARROW 68.0f
#define ICON 20.0f

static const char *const names[] = {"Library", "Search", "Tags", "Settings"}; // by SidebarItem

static bool is_wide(const DrawList *list)
{
    if (theme.sidebar_size != SIDEBAR_AUTO)
        return theme.sidebar_size == SIDEBAR_WIDE;
    return (float)list->width >= WIDE_WINDOW * list->scale;
}

float sidebar_width(const DrawList *list)
{
    if (theme.sidebar_size == SIDEBAR_HIDDEN)
        return 0;
    return roundf((is_wide(list) ? WIDE : NARROW) * list->scale);
}

// A rounded box, given in units of the icon.
static void box(DrawList *list, float x, float y, float dx, float dy, float w, float h,
                float radius, uint32_t color)
{
    float s = list->scale;
    draw_quad(list, (Quad){.x = x + dx * s, .y = y + dy * s, .w = w * s, .h = h * s,
                           .radius = radius * s, .color = color});
}

static void draw_icon(DrawList *list, SidebarItem item, float x, float y, uint32_t color,
                      uint32_t behind)
{
    switch (item) {
    case SIDE_LIBRARY: // books on a shelf
        box(list, x, y, 2, 3, 4, 14, 1, color);
        box(list, x, y, 8, 3, 4, 14, 1, color);
        box(list, x, y, 14, 6, 4, 11, 1, color);
        break;
    case SIDE_SEARCH: // a magnifying glass
        box(list, x, y, 2, 2, 12, 12, 6, color);
        box(list, x, y, 4, 4, 8, 8, 4, behind);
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
            box(list, x, y, 2, line, 16, 2, 1, color);
            box(list, x, y, knob, line - 2, 6, 6, 3, behind);
            box(list, x, y, knob + 1, line - 1, 4, 4, 2, color);
        }
        break;
    default:
        break;
    }
}

int sidebar_draw(DrawList *list, SidebarItem current)
{
    float s = list->scale, w = sidebar_width(list);
    bool wide = is_wide(list);
    draw_quad(list, (Quad){.w = w, .h = (float)list->height, .color = theme.sidebar});
    if (wide)
        text_draw(list, "Manga Reader", 24 * s, 45 * s, 16 * s, theme.text, w - 32 * s);

    int clicked = -1;
    float pad = roundf((wide ? 12 : 6) * s), row = roundf((wide ? 42 : 58) * s);
    float y = roundf((wide ? 72 : 18) * s);
    for (int i = 0; i < SIDE_COUNT; i++, y += row + roundf(4 * s)) {
        bool hover = ui_hover(0, y, w, row), here = i == (int)current;
        uint32_t behind = here ? theme.sidebar_selected : hover ? theme.sidebar_hover : theme.sidebar;
        if (here || hover)
            draw_quad(list, (Quad){.x = pad, .y = y, .w = w - 2 * pad, .h = row, .radius = theme_radius(9 * s),
                                   .color = behind});
        uint32_t color = here || hover ? theme.text : theme.text_normal;
        uint32_t icon = here ? theme.accent : color;
        if (wide) {
            draw_icon(list, (SidebarItem)i, pad + roundf(12 * s),
                      y + roundf((row - ICON * s) / 2), icon, behind);
            text_draw(list, names[i], pad + 44 * s, ui_baseline(y, row, 14 * s), 14 * s, color,
                      w - 2 * pad - 50 * s);
        } else {
            float size = 11 * s, text_w = fminf(text_width(names[i], size), w - 2 * pad);
            draw_icon(list, (SidebarItem)i, roundf((w - ICON * s) / 2), y + roundf(9 * s), icon,
                      behind);
            text_draw(list, names[i], (w - text_w) / 2, y + 46 * s, size, color, text_w + 1);
        }
        if (ui_clicked(0, y, w, row))
            clicked = i;
    }
    return clicked;
}
