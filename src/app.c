#include "app.h"
#include "book.h"
#include "detail_view.h"
#include "download.h"
#include "library.h"
#include "library_view.h"
#include "reader_view.h"
#include "settings.h"
#include "store.h"
#include "ui.h"

#include <stdio.h>
#include <string.h>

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
static bool link_to_open; // see app_paste; for the next EVENT_PASTE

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

// ---------------------------------------------------------------- Downloads

void app_paste(bool to_open_manga)
{
    link_to_open = to_open_manga;
    plat_paste();
}

static void on_paste(const char *text)
{
    const char *title = link_to_open ? book_update()->title : NULL;
    link_to_open = false;
    if (screen == &reader_screen)
        return;
    char link[500];
    text += strspn(text, " \t\r\n");
    size_t length = strcspn(text, " \t\r\n");
    snprintf(link, sizeof link, "%.*s", (int)(length < sizeof link ? length : 0), text);
    if (download_look_up(link, title, settings_get()->language))
        ui_say("Asking the site...", true);
    else
        ui_say("Copy the address of a manga on mangadex.org first", false);
}

void app_refresh(void)
{
    const Book *book = book_update();
    bool any = false;
    for (int i = 0; i < book->stored.source_count; i++)
        any = download_look_up(book->stored.sources[i].url, book->title,
                               settings_get()->language) || any;
    if (any)
        ui_say("Looking for new chapters...", true);
}

static void take_look_up(const DownloadResult *result)
{
    char text[256];
    if (result->error) {
        snprintf(text, sizeof text, "%s: %s", result->site->name, result->error);
        ui_say(text, false);
        return;
    }
    store_sync(result->manga, &result->found.manga);
    const Book *book = book_update();
    if (book->title && strcmp(book->title, result->manga) == 0)
        book_reload();
    if (result->added)
        library_rescan();
    if (!result->asked_for_new)
        snprintf(text, sizeof text, "%s is up to date", result->site->name);
    else
        snprintf(text, sizeof text, result->added ? "Added %.180s"
                                                  : "%.180s was in your library already",
                 result->manga);
    ui_say(text, false);
    // Somebody who has gone on to something else stays there.
    if (result->asked_for_new && screen == &library_screen)
        app_show_manga(result->manga);
}

static void take_downloads(void)
{
    DownloadResult result;
    while (download_take(&result)) {
        if (result.chapter) {
            store_downloaded(result.manga, result.chapter, result.offer);
            book_add_pages(result.manga, result.chapter, result.pages, result.offer);
            library_reload(result.manga);
        } else {
            take_look_up(&result);
        }
        download_free(&result);
    }
}

// ---------------------------------------------------------------- Screens

void app_draw(DrawList *list)
{
    take_downloads();
    const Screen *drawn;
    do { // again if a click has led to another screen
        drawn = screen;
        list->count = list->upcoming_count = 0;
        float dt = ui_begin();
        screen->draw(list, dt);
        if (screen == drawn)
            ui_draw_message(list, dt);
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
    if (event->type == EVENT_PASTE)
        on_paste(event->text);
    else if (!ui_menu_event(event))
        screen->event(event);
}

void app_start(const char *library_path)
{
    library_start(library_path);
    store_start(library_path);
    download_start(library_path);
}

void app_stop(void)
{
    if (screen == &reader_screen)
        reader_view_close();
    download_stop();
    DownloadResult result;
    while (download_take(&result)) {
        if (result.chapter)
            store_downloaded(result.manga, result.chapter, result.offer);
        else if (!result.error)
            store_sync(result.manga, &result.found.manga);
        download_free(&result);
    }
    book_stop();
    store_stop();
    library_stop();
    screen = &library_screen;
}
