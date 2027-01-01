#include "tags_view.h"
#include "app.h"
#include "library.h"
#include "tags.h"
#include "ui.h"

#include <math.h>
#include <stdio.h>

// Logical units.
#define HEADER 88.0f
#define GAP 10.0f
#define BOX 48.0f       // height
#define MIN_WIDTH 190.0f

static struct {
    Scroll scroll;
    int selected; // -1: none
    bool show_selected;

    // From the last frame, for events.
    float height;
    int count, columns;
} v = {.selected = -1, .columns = 1};

void tags_view_reset(void)
{
    v.scroll = (Scroll){0};
    v.selected = -1;
}

static void draw_nothing(DrawList *list)
{
    float s = list->scale, y = (float)list->height / 2;
    if (!tags_ready() || library_update()->state == LIBRARY_SCANNING)
        return; // almost always there before anyone could read a message
    float icon = roundf(40 * s);
    icon_draw(list, ICON_TAGS, ((float)list->width - icon) / 2, y - 96 * s, icon, theme.text_faint);
    ui_centered(list, "No tags yet", y - 22 * s, 22 * s, theme.text);
    ui_centered(list, "They come from the websites that a manga is linked to", y + 10 * s, 14 * s,
                theme.text_normal);
}

void tags_view_draw(DrawList *list, float dt)
{
    list->background = theme.background;
    tags_update();
    const Tag *tags = tags_list(&v.count);
    float s = list->scale, width = (float)list->width / s;
    v.height = (float)list->height / s;
    if (v.selected >= v.count)
        v.selected = -1;

    float room = fmaxf(width - 2 * MARGIN, 60);
    v.columns = (int)fmaxf((room + GAP) / (MIN_WIDTH + GAP), 1);
    int rows = (v.count + v.columns - 1) / v.columns;
    if (v.show_selected && v.selected >= 0) {
        int row = v.selected / v.columns;
        float top = HEADER + (float)row * (BOX + GAP);
        v.scroll.target = fminf(v.scroll.target, row ? top - GAP : 0);
        v.scroll.target = fmaxf(v.scroll.target, top + BOX + MARGIN - v.height);
    }
    v.show_selected = false;
    float limit = fmaxf(HEADER + (float)rows * (BOX + GAP) - GAP + MARGIN - v.height, 0);
    ui_scroll(&v.scroll, limit, dt);
    float offset = roundf(v.scroll.position * s), left = roundf(MARGIN * s);

    heading_draw(list, "Tags", left, TITLE_LINE * s - offset, TITLE_SIZE * s, theme.text, 0);
    if (v.count == 0) {
        draw_nothing(list);
        return;
    }
    char text[32];
    snprintf(text, sizeof text, "%d", v.count);
    text_draw(list, text, left + heading_width("Tags", TITLE_SIZE * s) + 14 * s, TITLE_LINE * s - offset, 14 * s,
              theme.text_dim, 0);

    float gap = roundf(GAP * s), h = roundf(BOX * s), size = 15 * s;
    float w = floorf((room * s - gap * (float)(v.columns - 1)) / (float)v.columns);
    for (int i = 0; i < v.count; i++) {
        float x = left + (float)(i % v.columns) * (w + gap);
        float y = roundf(HEADER * s) + (float)(i / v.columns) * (h + gap) - offset;
        if (y + h < 0 || y > (float)list->height)
            continue;
        bool hover = ui_hover(x, y, w, h), selected = i == v.selected;
        if (selected) {
            float ring = roundf(2 * s);
            draw_quad(list, (Quad){.x = x - ring, .y = y - ring, .w = w + 2 * ring,
                                   .h = h + 2 * ring, .radius = theme_radius(10 * s) + ring, .color = theme.accent});
        }
        draw_quad(list, (Quad){.x = x, .y = y, .w = w, .h = h, .radius = theme_radius(10 * s),
                               .color = hover ? theme.card_hover : theme.card});
        snprintf(text, sizeof text, "%d", tags[i].count);
        float pad = 14 * s, count_w = text_width(text, 13 * s);
        text_draw(list, tags[i].name, x + pad, ui_baseline(y, h, size), size,
                  hover || selected ? theme.text : theme.text_normal,
                  fmaxf(w - count_w - 3 * pad, 1));
        text_draw(list, text, x + w - pad - count_w, ui_baseline(y, h, 13 * s), 13 * s, theme.text_dim,
                  0);
        if (ui_clicked(x, y, w, h)) {
            v.selected = -1;
            app_show_tag(tags[i].name);
            return;
        }
    }
    ui_scroll_bar(list, &v.scroll, limit);
}

static void select_tag(int index)
{
    if (v.count == 0)
        return;
    v.selected = index < 0 ? 0 : index >= v.count ? v.count - 1 : index;
    v.show_selected = true;
}

void tags_view_event(const Event *event)
{
    ui_scroll_event(&v.scroll, event);
    if (event->type != EVENT_KEY)
        return;
    int count;
    const Tag *tags = tags_list(&count);
    switch (event->key) {
    case KEY_LEFT:
        select_tag(v.selected - 1);
        break;
    case KEY_RIGHT:
        select_tag(v.selected + 1);
        break;
    case KEY_UP:
        select_tag(v.selected >= v.columns ? v.selected - v.columns : v.selected);
        break;
    case KEY_DOWN:
        select_tag(v.selected < 0 ? 0 : v.selected + v.columns);
        break;
    case KEY_HOME:
        select_tag(0);
        break;
    case KEY_END:
        select_tag(v.count - 1);
        break;
    case KEY_PAGE_UP:
        v.scroll.target -= v.height * 0.85f;
        break;
    case KEY_PAGE_DOWN:
        v.scroll.target += v.height * 0.85f;
        break;
    case KEY_ENTER:
        if (v.selected >= 0 && v.selected < count)
            app_show_tag(tags[v.selected].name);
        break;
    case KEY_F:
        app_show_search(NULL, false);
        break;
    case KEY_S:
        app_show_settings();
        break;
    case KEY_F5:
        library_rescan();
        break;
    case KEY_BACK:
        app_show_library();
        break;
    default:
        break;
    }
}
