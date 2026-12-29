#include "library_view.h"
#include "library.h"
#include "text.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

// Logical units.
#define MARGIN 28.0f
#define GAP 20.0f
#define MIN_CARD 150.0f
#define HEADER 84.0f
#define CAPTION 46.0f

#define BACKGROUND 0x16161C
#define CARD 0xFF24242C
#define ACCENT 0xFF7C9CFF
#define TEXT_BRIGHT 0xFFECECF2
#define TEXT_NORMAL 0xFFC4C4D0
#define TEXT_DIM 0xFF80808E
#define TEXT_FAINT 0xFF4C4C5A

static struct {
    float scroll, scroll_target; // logical units
    float bar;                   // visibility of the scroll bar, 0 to 1
    int selected;                // -1: none
    bool show_selected;          // scroll until the selected card is visible
    bool has_pointer;
    float pointer_x, pointer_y; // physical pixels
    bool clicked;               // since the last frame
    uint64_t last_frame;
    bool animating;
    bool drawn; // at least one frame

    // From the last frame, for events.
    float height;
    int count, columns;
    float row;
} v = {.selected = -1, .columns = 1};

static uint32_t with_opacity(uint32_t color, float opacity)
{
    return (color & 0xFFFFFF) | (uint32_t)(opacity * 255 + 0.5f) << 24;
}

// Moves value towards target, quickly at first. Asks for another frame until
// it is there.
static float approach(float value, float target, float speed, float dt, float close_enough)
{
    value += (target - value) * (1 - expf(-dt * speed));
    if (fabsf(target - value) < close_enough)
        return target;
    v.animating = true;
    return value;
}

static void centered(DrawList *list, const char *text, float y, float size, uint32_t color)
{
    float width = text_width(text, size), room = (float)list->width - 2 * MARGIN * list->scale;
    float x = ((float)list->width - fminf(width, room)) / 2;
    text_draw(list, text, x, y, size, color, room);
}

static void draw_message(DrawList *list, const Library *library)
{
    float s = list->scale, y = (float)list->height / 2;
    char where[1200];
    if (library->state == LIBRARY_SCANNING)
        return; // almost always over before anyone could read a message
    centered(list, library->state == LIBRARY_MISSING ? "No library folder yet"
                                                     : "Your library is empty",
             y - 22 * s, 22 * s, TEXT_BRIGHT);
    snprintf(where, sizeof where, "Put each manga in its own folder inside %s", library->path);
    centered(list, where, y + 10 * s, 14 * s, TEXT_NORMAL);
    centered(list, "Then press F5", y + 34 * s, 14 * s, TEXT_DIM);
}

static void draw_card(DrawList *list, Manga *manga, int index, float x, float y, float w, float h,
                      float dt)
{
    float s = list->scale;
    bool hover = v.has_pointer && v.pointer_x >= x && v.pointer_x < x + w && v.pointer_y >= y &&
                 v.pointer_y < y + h;
    bool selected = index == v.selected;
    manga->grow = approach(manga->grow, hover, 18, dt, 0.01f);
    if (manga->cover.width)
        manga->fade = v.drawn ? approach(manga->fade, 1, 10, dt, 0.01f) : 1;

    float g = roundf(manga->grow * 4 * s);
    Quad card = {.x = x - g, .y = y - g, .w = w + 2 * g, .h = h + 2 * g, .radius = 8 * s,
                 .color = CARD};
    if (selected) {
        float ring = roundf(3 * s);
        draw_quad(list, (Quad){.x = card.x - ring, .y = card.y - ring, .w = card.w + 2 * ring,
                               .h = card.h + 2 * ring, .radius = card.radius + ring,
                               .color = ACCENT});
    }
    // The card shows until the cover is in place. Pixels still being around
    // means that the GPU may not have the picture yet.
    if (!manga->cover.width || manga->cover.pixels || manga->fade < 1)
        draw_quad(list, card);
    if (manga->cover.width) {
        card.kind = QUAD_IMAGE;
        card.image = &manga->cover;
        card.color = with_opacity(0, manga->fade);
        draw_quad(list, card);
    } else if (manga->state == MANGA_LOADED) {
        char letter[5] = {manga->title[0]}; // with the rest of its UTF-8 bytes
        for (int i = 1; i < 4 && ((unsigned char)manga->title[i] >> 6) == 2; i++)
            letter[i] = manga->title[i];
        float size = 56 * s;
        text_draw(list, letter, x + (w - text_width(letter, size)) / 2, y + h / 2 + size * 0.36f,
                  size, TEXT_FAINT, 0);
    }

    text_draw(list, manga->title, x, y + h + 22 * s, 14 * s,
              hover || selected ? TEXT_BRIGHT : TEXT_NORMAL, w);
    if (manga->state == MANGA_LOADED) {
        char chapters[32];
        snprintf(chapters, sizeof chapters, manga->chapters == 1 ? "%d chapter" : "%d chapters",
                 manga->chapters);
        text_draw(list, chapters, x, y + h + 39 * s, 12 * s, TEXT_DIM, w);
    }
}

void library_view_draw(DrawList *list)
{
    uint64_t now = plat_now_ns();
    // When nothing was moving, the time since the last frame means nothing.
    float dt = v.animating ? fminf((float)(now - v.last_frame) / 1e9f, 0.25f) : 1 / 60.0f;
    v.last_frame = now;
    v.animating = false;

    list->background = BACKGROUND;
    Library *library = library_update();
    if (library->count == 0) {
        draw_message(list, library);
        v.count = 0;
        v.scroll = v.scroll_target = 0;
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
        v.scroll_target = fminf(v.scroll_target, v.selected < v.columns ? 0 : top - GAP);
        v.scroll_target = fmaxf(v.scroll_target, top + v.row - v.height);
    }
    v.show_selected = false;
    float limit = fmaxf(HEADER + (float)rows * v.row + MARGIN - GAP - v.height, 0);
    v.scroll_target = fmaxf(0, fminf(v.scroll_target, limit));
    float before = v.scroll;
    v.scroll = approach(v.scroll, v.scroll_target, 18, dt, 0.3f);
    if (v.scroll > limit)
        v.scroll = limit;
    if (v.scroll != before && v.drawn)
        v.bar = 1;
    else
        v.bar = approach(v.bar, 0, 3, dt, 0.02f);

    // Everything moves by the same whole number of pixels, so that text stays
    // sharp and nothing wobbles.
    float offset = roundf(v.scroll * s);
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
    if (v.clicked) {
        // Nothing under the pointer: clear the selection.
        int column = (int)floorf((v.pointer_x - left) / step_x);
        int row = (int)floorf((v.pointer_y + offset - top) / step);
        int index = row * v.columns + column;
        bool hit = column >= 0 && column < v.columns && row >= 0 && index < v.count &&
                   v.pointer_x - left - (float)column * step_x < w &&
                   v.pointer_y + offset - top - (float)row * step < h;
        v.selected = hit ? index : -1;
        v.clicked = false;
    }
    for (int i = first_row * v.columns; i < last_row * v.columns && i < v.count; i++)
        draw_card(list, &library->manga[i], i,
                  left + (float)(i % v.columns) * step_x,
                  top + (float)(i / v.columns) * step - offset, w, h, dt);

    if (v.bar > 0 && limit > 0) {
        float view = (float)list->height, length = view * v.height / (limit + v.height);
        length = fmaxf(length, 30 * s);
        draw_quad(list, (Quad){.x = (float)list->width - 8 * s,
                               .y = (view - length) * v.scroll / limit + 2 * s, .w = 5 * s,
                               .h = length - 4 * s, .radius = 3 * s,
                               .color = with_opacity(0x8A8A98, 0.7f * v.bar)});
    }

    // Load what is visible, then one screen ahead; keep two screens around.
    int screen = (last_row - first_row + 1) * v.columns;
    int first = first_row * v.columns, last = last_row * v.columns;
    int ahead = last + screen > v.count ? v.count : last + screen;
    library_want(first, ahead, first - 2 * screen < 0 ? 0 : first - 2 * screen,
                 last + 2 * screen > v.count ? v.count : last + 2 * screen);

    v.drawn = true;
    v.animating = v.animating || v.bar == 1; // the bar has yet to fade
    if (v.animating)
        plat_request_redraw();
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
        int row = (int)ceilf((v.scroll - HEADER) / fmaxf(v.row, 1));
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
        v.scroll_target -= v.height * 0.85f;
        break;
    case KEY_PAGE_DOWN:
        v.scroll_target += v.height * 0.85f;
        break;
    case KEY_HOME:
        v.scroll_target = 0;
        break;
    case KEY_END:
        v.scroll_target = (float)(v.count / v.columns + 2) * v.row; // cut down when drawing
        break;
    case KEY_ESCAPE:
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
    switch (event->type) {
    case EVENT_POINTER:
        v.has_pointer = true;
        v.pointer_x = event->x;
        v.pointer_y = event->y;
        break;
    case EVENT_POINTER_LEFT:
        v.has_pointer = false;
        break;
    case EVENT_CLICK:
        v.clicked = true;
        v.pointer_x = event->x;
        v.pointer_y = event->y;
        break;
    case EVENT_SCROLL:
        v.scroll_target += event->amount;
        if (event->smooth)
            v.scroll = v.scroll_target;
        break;
    case EVENT_KEY:
        on_key(event->key);
        break;
    }
}
