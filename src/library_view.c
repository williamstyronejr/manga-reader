#include "library_view.h"
#include "app.h"
#include "library.h"
#include "text.h"
#include "ui.h"

#include <math.h>
#include <stdio.h>

// Logical units.
#define MARGIN 28.0f
#define GAP 20.0f
#define MIN_CARD 150.0f
#define HEADER 84.0f
#define CAPTION 46.0f

static struct {
    Scroll scroll;
    int selected;       // -1: none
    bool show_selected; // scroll until the selected card is visible
    bool drawn;         // at least one frame

    // From the last frame, for events.
    float height;
    int count, columns;
    float row;
} v = {.selected = -1, .columns = 1};

static void draw_message(DrawList *list, const Library *library)
{
    float s = list->scale, y = (float)list->height / 2;
    char where[1200];
    if (library->state == LIBRARY_SCANNING)
        return; // almost always over before anyone could read a message
    ui_centered(list, library->state == LIBRARY_MISSING ? "No library folder yet"
                                                        : "Your library is empty",
                y - 22 * s, 22 * s, TEXT_BRIGHT);
    snprintf(where, sizeof where, "Put each manga in its own folder inside %s", library->path);
    ui_centered(list, where, y + 10 * s, 14 * s, TEXT_NORMAL);
    ui_centered(list, "Then press F5", y + 34 * s, 14 * s, TEXT_DIM);
}

static void draw_card(DrawList *list, Manga *manga, int index, float x, float y, float w, float h,
                      float dt)
{
    float s = list->scale;
    bool hover = ui_hover(x, y, w, h);
    bool selected = index == v.selected;
    manga->grow = ui_approach(manga->grow, hover, 18, dt, 0.01f);
    if (manga->cover.width)
        manga->fade = v.drawn ? ui_approach(manga->fade, 1, 10, dt, 0.01f) : 1;

    float g = roundf(manga->grow * 4 * s);
    Quad card = {.x = x - g, .y = y - g, .w = w + 2 * g, .h = h + 2 * g, .radius = 8 * s,
                 .color = CARD};
    if (selected) {
        float ring = roundf(3 * s);
        draw_quad(list, (Quad){.x = card.x - ring, .y = card.y - ring, .w = card.w + 2 * ring,
                               .h = card.h + 2 * ring, .radius = card.radius + ring,
                               .color = ACCENT});
    }
    ui_cover(list, card, &manga->cover, manga->fade,
             manga->state == MANGA_LOADED ? manga->title : NULL);

    text_draw(list, manga->title, x, y + h + 22 * s, 14 * s,
              hover || selected ? TEXT_BRIGHT : TEXT_NORMAL, w);
    if (manga->state == MANGA_LOADED) {
        char chapters[32];
        snprintf(chapters, sizeof chapters, manga->chapters == 1 ? "%d chapter" : "%d chapters",
                 manga->chapters);
        text_draw(list, chapters, x, y + h + 39 * s, 12 * s, TEXT_DIM, w);
    }
}

void library_view_draw(DrawList *list, float dt)
{
    list->background = BACKGROUND;
    Library *library = library_update();
    if (library->count == 0) {
        draw_message(list, library);
        v.count = 0;
        v.scroll = (Scroll){0};
        v.drawn = true;
        return;
    }

    float s = list->scale, width = (float)list->width / s;
    v.height = (float)list->height / s;
    v.count = library->count;
    if (v.selected >= v.count)
        v.selected = -1;

    int columns = (int)((width - 2 * MARGIN + GAP) / (MIN_CARD + GAP));
    v.columns = columns < 1 ? 1 : columns;
    float card_w = (width - 2 * MARGIN - GAP * (float)(v.columns - 1)) / (float)v.columns;
    card_w = floorf(fmaxf(card_w, 40) * s) / s; // whole pixels
    float card_h = roundf(card_w * 1.5f * s) / s;
    v.row = card_h + CAPTION + GAP;
    int rows = (v.count + v.columns - 1) / v.columns;

    if (v.show_selected && v.selected >= 0) {
        float top = HEADER + (float)(v.selected / v.columns) * v.row;
        v.scroll.target = fminf(v.scroll.target, v.selected < v.columns ? 0 : top - GAP);
        v.scroll.target = fmaxf(v.scroll.target, top + v.row - v.height);
    }
    v.show_selected = false;
    float limit = fmaxf(HEADER + (float)rows * v.row + MARGIN - GAP - v.height, 0);
    ui_scroll(&v.scroll, limit, dt);

    // Everything moves by the same whole number of pixels, so that text stays
    // sharp and nothing wobbles.
    float offset = roundf(v.scroll.position * s);
    float top = roundf(HEADER * s), step = roundf(v.row * s);
    float w = roundf(card_w * s), h = roundf(card_h * s), step_x = w + roundf(GAP * s);
    float left = roundf(((float)list->width - step_x * (float)v.columns + roundf(GAP * s)) / 2);

    char count[48];
    snprintf(count, sizeof count, "%d manga", v.count);
    text_draw(list, "Library", left, 52 * s - offset, 28 * s, TEXT_BRIGHT, 0);
    text_draw(list, count, left + text_width("Library", 28 * s) + 14 * s, 52 * s - offset, 14 * s,
              TEXT_DIM, 0);

    int first_row = (int)floorf((offset - top) / step);
    int last_row = (int)ceilf((offset - top + (float)list->height) / step);
    first_row = first_row < 0 ? 0 : first_row;
    last_row = last_row > rows ? rows : last_row;
    if (ui.clicked)
        v.selected = -1; // unless there is something under the pointer
    for (int i = first_row * v.columns; i < last_row * v.columns && i < v.count; i++) {
        float x = left + (float)(i % v.columns) * step_x;
        float y = top + (float)(i / v.columns) * step - offset;
        if (ui_clicked(x, y, w, h)) {
            v.selected = i;
            app_show_manga(library->manga[i].title);
            return;
        }
        draw_card(list, &library->manga[i], i, x, y, w, h, dt);
    }
    ui_scroll_bar(list, &v.scroll, limit);

    // Load what is visible, then one screen ahead; keep two screens around.
    int screen = (last_row - first_row + 1) * v.columns;
    int first = first_row * v.columns, last = last_row * v.columns;
    int ahead = last + screen > v.count ? v.count : last + screen;
    library_want(first, ahead, first - 2 * screen < 0 ? 0 : first - 2 * screen,
                 last + 2 * screen > v.count ? v.count : last + 2 * screen);

    v.drawn = true;
}

static void select_card(int index)
{
    if (v.count == 0)
        return;
    v.selected = index < 0 ? 0 : index >= v.count ? v.count - 1 : index;
    v.show_selected = true;
}

static void on_key(Key key)
{
    // The first arrow key selects something that is on screen.
    if (key >= KEY_LEFT && key <= KEY_DOWN && v.selected < 0) {
        int row = (int)ceilf((v.scroll.position - HEADER) / fmaxf(v.row, 1));
        select_card((row < 0 ? 0 : row) * v.columns);
        return;
    }
    switch (key) {
    case KEY_LEFT:
        select_card(v.selected - 1);
        break;
    case KEY_RIGHT:
        select_card(v.selected + 1);
        break;
    case KEY_UP:
        if (v.selected >= v.columns)
            select_card(v.selected - v.columns);
        break;
    case KEY_DOWN:
        if (v.selected / v.columns < (v.count - 1) / v.columns)
            select_card(v.selected + v.columns);
        break;
    case KEY_PAGE_UP:
        v.scroll.target -= v.height * 0.85f;
        break;
    case KEY_PAGE_DOWN:
        v.scroll.target += v.height * 0.85f;
        break;
    case KEY_HOME:
        v.scroll.target = 0;
        break;
    case KEY_END:
        v.scroll.target = (float)(v.count / v.columns + 2) * v.row; // cut down when drawing
        break;
    case KEY_ENTER:
        if (v.selected >= 0 && v.selected < v.count)
            app_show_manga(library_update()->manga[v.selected].title);
        break;
    case KEY_BACK:
        v.selected = -1;
        break;
    case KEY_F5:
        v.selected = -1;
        library_rescan();
        break;
    default:
        break;
    }
}

void library_view_event(const Event *event)
{
    if (event->type == EVENT_SCROLL)
        ui_scroll_event(&v.scroll, event);
    else if (event->type == EVENT_KEY)
        on_key(event->key);
}
