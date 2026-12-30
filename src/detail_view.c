#include "detail_view.h"
#include "app.h"
#include "book.h"
#include "library.h"
#include "text.h"
#include "ui.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

// Logical units.
#define MARGIN 28.0f
#define TOP 72.0f
#define ROW 44.0f
#define WIDE 640.0f // from here on, the cover gets a column of its own
#define MAX_LIST 900.0f

static struct {
    Scroll scroll;
    int selected; // -1: none
    bool show_selected;
    float fade; // of the cover

    // From the last frame, for events.
    float height;
    int count;
} v = {.selected = -1};

void detail_view_reset(void)
{
    memset(&v, 0, sizeof v);
    v.selected = -1;
    v.fade = 1; // usually the library has just shown the same cover
}

static Image *find_cover(const Book *book, float dt)
{
    Library *library = library_update();
    Manga *manga = library_find(book->title);
    if (!manga)
        return NULL;
    // Only this cover matters now. The others stay, for when we go back.
    int index = (int)(manga - library->manga);
    library_want(index, index + 1, 0, library->count);
    if (!manga->cover.width) {
        v.fade = 0;
        return NULL;
    }
    v.fade = ui_approach(v.fade, 1, 10, dt, 0.01f);
    return &manga->cover;
}

static void describe(const Book *book, char *text, size_t size)
{
    text[0] = 0;
    if (!book->listed)
        return;
    int pages = 0;
    for (int i = 0; i < book->chapter_count; i++) {
        if (book->chapters[i].pages < 0)
            pages = -1;
        if (pages >= 0)
            pages += book->chapters[i].pages;
    }
    int used = snprintf(text, size, book->chapter_count == 1 ? "%d chapter" : "%d chapters",
                        book->chapter_count);
    if (pages > 0)
        snprintf(text + used, size - (size_t)used,
                 pages == 1 ? "  \xC2\xB7  %d page" : "  \xC2\xB7  %d pages", pages);
}

void detail_view_draw(DrawList *list, float dt)
{
    list->background = BACKGROUND;
    Book *book = book_update();
    if (!book->title) { // out of memory
        app_show_library();
        return;
    }
    Image *cover = find_cover(book, dt);

    float s = list->scale, width = (float)list->width / s;
    v.height = (float)list->height / s;
    v.count = book->chapter_count;
    if (v.selected >= v.count)
        v.selected = v.count - 1;

    bool wide = width >= WIDE;
    float cover_w = wide ? 220 : 96, cover_h = cover_w * 1.5f;
    float text_left = MARGIN + cover_w + (wide ? 32 : 18);
    float list_left = wide ? text_left : MARGIN;
    float list_top = wide ? TOP + 84 : TOP + cover_h + 20;
    float list_width = fminf(width - list_left - MARGIN, MAX_LIST);

    if (v.show_selected && v.selected >= 0) {
        float top = list_top + (float)v.selected * ROW;
        v.scroll.target = fminf(v.scroll.target, v.selected ? top - ROW : 0);
        v.scroll.target = fmaxf(v.scroll.target, top + 2 * ROW - v.height);
    }
    v.show_selected = v.show_selected && !book->listed; // try again once they are known
    float limit = fmaxf(list_top + (float)v.count * ROW + MARGIN - v.height, 0);
    ui_scroll(&v.scroll, limit, dt);
    float offset = roundf(v.scroll.position * s);

    // In a wide window only the right column moves.
    float still = wide ? 0 : offset;
    float back_x = (MARGIN - 10) * s, back_y = 22 * s - still, back_h = 34 * s;
    float back_w = text_width("\xE2\x86\x90  Library", 14 * s) + 20 * s;
    bool back = ui_hover(back_x, back_y, back_w, back_h);
    if (back)
        draw_quad(list, (Quad){.x = back_x, .y = back_y, .w = back_w, .h = back_h,
                               .radius = 8 * s, .color = CARD});
    text_draw(list, "\xE2\x86\x90  Library", back_x + 10 * s, ui_baseline(back_y, back_h, 14 * s),
              14 * s, back ? TEXT_BRIGHT : TEXT_NORMAL, 0);
    if (ui_clicked(back_x, back_y, back_w, back_h)) {
        app_show_library();
        return;
    }

    ui_cover(list, (Quad){.x = roundf(MARGIN * s), .y = roundf(TOP * s) - still,
                          .w = roundf(cover_w * s), .h = roundf(cover_h * s), .radius = 10 * s,
                          .color = CARD},
             cover, v.fade, book->title);

    char about[64];
    describe(book, about, sizeof about);
    float room = (width - text_left - MARGIN) * s, x = roundf(text_left * s);
    text_draw(list, book->title, x, (TOP + 26) * s - offset, 28 * s, TEXT_BRIGHT, room);
    text_draw(list, about, x, (TOP + 54) * s - offset, 14 * s, TEXT_DIM, room);

    if (book->listed && v.count == 0)
        text_draw(list, "There is nothing to read in this folder yet", roundf(list_left * s),
                  (list_top + 24) * s, 15 * s, TEXT_NORMAL, list_width * s);

    float left = roundf((list_left - 12) * s), row_w = roundf((list_width + 24) * s);
    float top = roundf(list_top * s) - offset, row = roundf(ROW * s);
    int first = (int)fmaxf(floorf(-top / row), 0);
    for (int i = first; i < v.count && top + (float)i * row < (float)list->height; i++) {
        const Chapter *chapter = &book->chapters[i];
        float y = top + (float)i * row;
        bool hover = ui_hover(left, y, row_w, row), selected = i == v.selected;
        if (ui_clicked(left, y, row_w, row)) {
            v.selected = i;
            app_show_chapter(i);
            return;
        }
        if (hover || selected)
            draw_quad(list, (Quad){.x = left, .y = y + s, .w = row_w, .h = row - 2 * s,
                                   .radius = 8 * s, .color = CARD});
        if (selected)
            draw_quad(list, (Quad){.x = left, .y = y + 11 * s, .w = 3 * s, .h = row - 22 * s,
                                   .radius = 1.5f * s, .color = ACCENT});

        char pages[24] = "";
        if (chapter->pages >= 0)
            snprintf(pages, sizeof pages, chapter->pages == 1 ? "%d page" : "%d pages",
                     chapter->pages);
        float pages_w = text_width(pages, 13 * s), right = left + row_w - 12 * s;
        text_draw(list, chapter->title, left + 12 * s, ui_baseline(y, row, 15 * s), 15 * s,
                  hover || selected ? TEXT_BRIGHT : TEXT_NORMAL, row_w - 48 * s - pages_w);
        text_draw(list, pages, right - pages_w, ui_baseline(y, row, 13 * s), 13 * s, TEXT_DIM, 0);
    }
    ui_scroll_bar(list, &v.scroll, limit);
}

static void select_chapter(int index)
{
    if (v.count == 0)
        return;
    v.selected = index < 0 ? 0 : index >= v.count ? v.count - 1 : index;
    v.show_selected = true;
}

void detail_view_event(const Event *event)
{
    if (event->type == EVENT_SCROLL)
        ui_scroll_event(&v.scroll, event);
    if (event->type != EVENT_KEY)
        return;
    switch (event->key) {
    case KEY_UP:
        select_chapter(v.selected - 1);
        break;
    case KEY_DOWN:
        select_chapter(v.selected + 1);
        break;
    case KEY_PAGE_UP:
        v.scroll.target -= v.height * 0.85f;
        break;
    case KEY_PAGE_DOWN:
        v.scroll.target += v.height * 0.85f;
        break;
    case KEY_HOME:
        select_chapter(0);
        break;
    case KEY_END:
        select_chapter(v.count - 1);
        break;
    case KEY_ENTER:
        if (v.count) {
            select_chapter(v.selected); // the first one if none was selected
            app_show_chapter(v.selected);
        }
        break;
    case KEY_BACK:
        app_show_library();
        break;
    case KEY_F5:
        book_open(library_path(), book_update()->title);
        break;
    default:
        break;
    }
}

void detail_view_select(int chapter)
{
    v.selected = chapter;
    v.show_selected = true;
}
