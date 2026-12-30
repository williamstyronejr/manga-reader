#include "app.h"
#include "book.h"
#include "detail_view.h"
#include "library.h"
#include "library_view.h"
#include "reader_view.h"
#include "store.h"
#include "ui.h"

#define DOUBLE_CLICK_NS 300000000u

typedef struct {
    void (*draw)(DrawList *list, float dt);
    void (*event)(const Event *event);
} Screen;

static const Screen library_screen = {library_view_draw, library_view_event};
static const Screen detail_screen = {detail_view_draw, detail_view_event};
static const Screen reader_screen = {reader_view_draw, reader_view_event};

static const Screen *screen = &library_screen;
static uint64_t switched; // when the screen last changed

static void show(const Screen *next)
{
    screen = next;
    switched = plat_now_ns();
    ui.clicked = false;
    ui_menu_close();
}

void app_show_library(void)
{
    book_close();
    show(&library_screen);
}

void app_show_manga(const char *title)
{
    if (title) {
        book_open(library_path(), title);
        detail_view_reset();
    } else {
        book_read(-1);
    }
    show(&detail_screen);
}

void app_show_chapter(int chapter)
{
    reader_view_open(chapter);
    show(&reader_screen);
}

void app_draw(DrawList *list)
{
    const Screen *drawn;
    do { // again if a click has led to another screen
        drawn = screen;
        list->count = list->upcoming_count = 0;
        screen->draw(list, ui_begin());
        ui_end();
    } while (screen != drawn);
}

void app_event(const Event *event)
{
    // The second half of a double click is not meant for the screen that the
    // first half has opened.
    if (event->type == EVENT_CLICK && plat_now_ns() - switched < DOUBLE_CLICK_NS)
        return;
    ui_event(event);
    if (!ui_menu_event(event))
        screen->event(event);
}

void app_start(const char *library_path)
{
    library_start(library_path);
    store_start(library_path);
}

void app_stop(void)
{
    if (screen == &reader_screen)
        reader_view_close();
    book_stop();
    store_stop();
    library_stop();
    screen = &library_screen;
}
