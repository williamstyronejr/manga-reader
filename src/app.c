#include "app.h"
#include "book.h"
#include "config.h"
#include "detail_view.h"
#include "download.h"
#include "fs.h"
#include "library.h"
#include "library_view.h"
#include "names.h"
#include "news.h"
#include "online.h"
#include "publications.h"
#include "reader_view.h"
#include "recent.h"
#include "remove.h"
#include "search.h"
#include "search_view.h"
#include "settings.h"
#include "settings_view.h"
#include "sidebar.h"
#include "store.h"
#include "tags.h"
#include "tags_view.h"
#include "text.h"
#include "trash.h"
#include "ui.h"
#include "updates.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DOUBLE_CLICK_NS 300000000u

typedef struct {
    void (*draw)(DrawList *list, float dt);
    void (*event)(const Event *event);
    bool types; // has a text box
} Screen;

static const Screen library_screen = {library_view_draw, library_view_event, false};
static const Screen detail_screen = {detail_view_draw, detail_view_event, false};
static const Screen reader_screen = {reader_view_draw, reader_view_event, false};

static const Screen tags_screen = {tags_view_draw, tags_view_event, false};
static const Screen tag_screen = {library_view_draw_tag, library_view_tag_event, false};
static const Screen search_screen = {search_view_draw, search_view_event, true};
static const Screen settings_screen = {settings_view_draw, settings_view_event, true};

static const Screen *screen = &library_screen;
static const Screen *manga_from = &library_screen; // where the open manga was chosen
static uint64_t switched; // when the screen last changed
static bool link_to_open; // see app_paste; for the next EVENT_PASTE
static bool open_added;   // open the next manga that gets added
static bool reading_on;   // see app_read_on; the chapters have yet to be listed
static int frames;        // drawn so far, up to 3
static float above;       // the screen, in the last frame: see draw_screen
static char *folder;      // of the library
static bool pretend;      // see app_pretend
static UpdatesInfo checked; // the last check, if...
static bool telling;      // ...the user has yet to be told what has come of it

// Manga that sites have been asked about, in the order the answers came. Before one gets a
// folder, it has to be clear that it is not in the library already.
typedef struct Arrival {
    struct Arrival *next;
    DownloadResult result;
    bool told; // the user, that there will be a question
} Arrival;
static struct {
    Arrival *first;
    bool asking; // the user, about the first
    int answer;  // or -1. Waits for the next frame: this one may show the library as it is
    char folders[MAX_SIMILAR][1024]; // that it may be the same as
    int count;
    bool blocked; // something else has to close before the user can be asked
} arrivals = {.answer = -1};

// See app_download_again; once the old copy is gone.
static struct {
    char manga[1024], chapter[1024]; // the latter is "" if there is none
    char site[100], url[500];
    int64_t offer;
} again;

static void show(const Screen *next)
{
    screen = next;
    switched = plat_now_ns();
    ui.clicked = open_added = reading_on = false;
    ui_menu_close();
    plat_text_input(next->types);
    plat_request_redraw();
}

// The user has looked at the manga, and at what is new in it.
static void close_book(void)
{
    const char *title = book_update()->title;
    if (title)
        news_seen(title);
    book_close();
}

void app_show_library(void)
{
    close_book();
    recent_load();
    show(&library_screen);
}

static void open_book(const char *title)
{
    const char *before = book_update()->title;
    if (before)
        news_seen(before);
    news_seen(title);
    book_open(library_path(), title); // the title may belong to the book before
    detail_view_reset();
}

void app_show_manga(const char *title)
{
    if (title && remove_is_going(title, NULL)) {
        app_show_library(); // it will be gone in a moment
        return;
    }
    if (title) {
        manga_from = screen == &search_screen || screen == &tag_screen ? screen : &library_screen;
        open_book(title);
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

void app_read_on(const char *title)
{
    if (remove_is_going(title, NULL))
        return;
    manga_from = &library_screen;
    open_book(title);
    reading_on = true;
    plat_request_redraw();
}

// The library stays until it is clear which chapter it is. That takes a moment.
static void read_on(void)
{
    const Book *book = book_update();
    if (!reading_on || !book->listed)
        return;
    bool started;
    int next = book_next(book, &started);
    if (book_can_read(book, next))
        app_show_chapter(next);
    else
        show(&detail_screen); // to choose another
}

void app_show_search(const char *words, bool for_open_manga)
{
    names_want();
    search_view_open(words, for_open_manga);
    show(&search_screen);
}

void app_show_settings(void)
{
    settings_view_open();
    show(&settings_screen);
}

void app_show_tags(void)
{
    close_book();
    tags_want();
    show(&tags_screen);
}

void app_show_tag(const char *tag)
{
    library_view_set_tag(tag);
    close_book(); // the text may have been from there
    tags_want();
    show(&tag_screen);
}

void app_leave_manga(void)
{
    if (manga_from == &library_screen) {
        app_show_library();
        return;
    }
    close_book();
    if (manga_from == &tag_screen)
        show(&tag_screen);
    else
        app_show_search(NULL, false);
}

const char *app_manga_is_from(void)
{
    return manga_from == &library_screen ? "Library"
           : manga_from == &tag_screen   ? library_view_tag() : "Search";
}

// ---------------------------------------------------------------- Downloads

void app_paste(bool to_open_manga)
{
    link_to_open = to_open_manga;
    plat_paste();
}

void app_add(const char *link, bool to_open_manga)
{
    const char *title = to_open_manga ? book_update()->title : NULL;
    if (!download_look_up(link, title, settings_get()->language, false)) {
        ui_say("Copy the address of a manga on mangadex.org first", false);
        return;
    }
    names_want();
    if (to_open_manga && screen == &search_screen)
        app_show_manga(NULL);
    open_added = !to_open_manga;
    ui_say("Asking the site...", true);
}

bool app_is_adding(const char *link)
{
    bool adding = download_is_asking(link);
    for (const Arrival *a = arrivals.first; a && !adding; a = a->next)
        adding = strcmp(a->result.found.manga.url, link) == 0;
    return adding;
}

void app_stay(void)
{
    open_added = false;
}

static void on_paste(const Event *event)
{
    bool to_open_manga = link_to_open;
    link_to_open = false;
    if (screen == &reader_screen)
        return;
    if (screen == &settings_screen) {
        screen->event(event);
        return;
    }
    char link[500];
    const char *text = event->text + strspn(event->text, " \t\r\n");
    size_t length = strcspn(text, " \t\r\n");
    snprintf(link, sizeof link, "%.*s", (int)(length < sizeof link ? length : 0), text);
    if (screen == &search_screen && !extractor_for(link))
        screen->event(event); // words to look for
    else
        app_add(link, to_open_manga ||
                          (screen == &search_screen && search_view_is_for_open_manga()));
}

void app_refresh(void)
{
    const Book *book = book_update();
    bool any = false;
    for (int i = 0; i < book->stored.source_count; i++)
        any = download_look_up(book->stored.sources[i].url, book->title,
                               settings_get()->language, true) || any;
    if (any)
        ui_say("Looking for new chapters...", true);
    publications_load(); // the user may have changed what is on disk
}

void app_check(void)
{
    publications_load(); // as above
    if (updates_check())
        ui_say("Looking for new chapters...", true);
}

// Checks all manga for new chapters when it is time to, and tells about those. Not while
// drawing.
static void follow_updates(void)
{
    if (frames < 2)
        return; // the database has yet to be opened
    Update update;
    while (updates_take(&update)) {
        if (!library_find(update.manga) || remove_is_going(update.manga, NULL)) {
            updates_free(&update);
            continue;
        }
        const SiteManga *found = &update.found.manga;
        if (update.only_publication) {
            store_set_publication(update.manga, found->url, found->publication);
        } else {
            store_sync_news(update.manga, found, settings_get()->language);
            const char *open = book_update()->title;
            if (open && strcmp(open, update.manga) == 0)
                book_reload();
        }
        updates_free(&update);
    }
    UpdatesInfo info;
    UpdatesEvent event = updates_run(!settings_get()->no_updates && !pretend, &info);
    if (event == UPDATES_BEGUN && info.by_user)
        ui_say("Looking for new chapters...", true);
    if (event == UPDATES_OVER) {
        checked = info;
        telling = true;
        names_changed();
        tags_changed();
        news_load();
        publications_load();
    }
    if (!news_update())
        return;
    if (settings_get()->fetch_new && !pretend)
        news_download();
    // When the app has just been opened, the user is there to see it.
    news_announce(telling && !checked.first && !checked.by_user);
    if (telling && checked.by_user) {
        char text[160];
        snprintf(text, sizeof text, "%s: %s", checked.error ? checked.site : "",
                 checked.error ? checked.error : "");
        ui_say(checked.error ? text : news_waiting() ? "" : "No new chapters", false);
    }
    telling = false;
}

// What the user is waiting for to read it goes first.
static void share_connection(void)
{
    download_pause(online_is_busy());
}

void app_work(void)
{
    follow_updates();
    share_connection();
}

void app_pictures_lost(void)
{
    library_pictures_lost();
    book_pictures_lost();
    search_pictures_lost();
    detail_view_pictures_lost();
}

void app_set_title(const char *title)
{
    store_set_title(book_update()->title, title);
    store_load_names(CHOSEN_NAMES);
}

void app_remove_source(int source)
{
    const Book *book = book_update();
    const StoredManga *stored = &book->stored;
    if (source < 0 || source >= stored->source_count)
        return;
    int64_t *offers = malloc(((size_t)stored->offer_count + 1) * sizeof *offers);
    int count = 0;
    for (int i = 0; offers && i < stored->offer_count; i++)
        if (stored->offers[i].source == source)
            offers[count++] = stored->offers[i].id;
    if (offers)
        download_cancel_offers(book->title, offers, count);
    free(offers);
    char text[160];
    snprintf(text, sizeof text, "Removed %.100s. What you have downloaded is still there",
             stored->sources[source].site);
    ui_say(text, false);
    store_remove_source(book->title, stored->sources[source].id);
    store_load_names(CHOSEN_NAMES); // the title may have been from there
    names_changed();
    tags_changed();
    news_load(); // some may have been from there
    publications_load();
    book_reload();
}

static void take_chosen_names(void)
{
    StoredNames chosen;
    if (!store_take_names(CHOSEN_NAMES, &chosen))
        return;
    library_set_names(chosen);
    book_renamed();
}

static void drop_arrival(void)
{
    Arrival *first = arrivals.first;
    arrivals.first = first->next;
    arrivals.asking = false;
    download_free(&first->result);
    free(first);
}

static void add_arrival(const char *name)
{
    download_add(&arrivals.first->result, name);
    drop_arrival();
}

static void add_new_arrival(void)
{
    const DownloadResult *result = &arrivals.first->result;
    char *name = names_new_folder(result->found.title, result->site->name);
    if (name) {
        add_arrival(name);
    } else {
        ui_say("The site gave this manga no title", false);
        drop_arrival();
    }
    free(name);
}

static void ask_about_arrival(const Similar *similar)
{
    const DownloadResult *result = &arrivals.first->result;
    char about[300], texts[MAX_SIMILAR][300];
    const char *answers[MAX_SIMILAR + 2];
    snprintf(about, sizeof about, "%s has it as \"%.200s\"", result->site->name,
             result->found.title);
    arrivals.count = similar->count;
    for (int i = 0; i < similar->count; i++) {
        snprintf(arrivals.folders[i], sizeof arrivals.folders[i], "%s", similar->folders[i]);
        snprintf(texts[i], sizeof texts[i], "Yes, it is \"%.250s\"",
                 library_name(similar->folders[i]));
        answers[i] = texts[i];
    }
    answers[similar->count] = "No, add it as another manga";
    answers[similar->count + 1] = "Do not add it";
    ui_say("", false);
    ui_ask("Is this a manga that you already have?", about, answers, similar->count + 2);
    arrivals.asking = true;
    switched = plat_now_ns(); // a click on its way is not an answer
}

static void take_answer(void)
{
    int answer = arrivals.answer;
    arrivals.answer = -1;
    if (answer < 0)
        return;
    if (answer < arrivals.count) {
        ui_say("Adding...", true);
        add_arrival(arrivals.folders[answer]);
    } else if (answer == arrivals.count) {
        names_update();
        ui_say("Adding...", true);
        add_new_arrival();
    } else {
        ui_say("Not added", false);
        drop_arrival();
    }
}

// Finds out where the manga that have arrived belong.
static void sort_arrivals(void)
{
    arrivals.blocked = false;
    take_answer();
    while (arrivals.first && !arrivals.asking) {
        names_update();
        // The one before may have the same title, so its folder has to be known.
        if (download_is_adding() || !names_ready() ||
            library_update()->state == LIBRARY_SCANNING)
            return; // there will be a frame when that is over
        const DownloadResult *result = &arrivals.first->result;
        const char *linked = names_with_link(result->found.manga.url);
        if (linked && remove_is_going(linked, NULL))
            return; // it can come back after that
        if (linked) {
            char name[1024];
            snprintf(name, sizeof name, "%s", linked);
            add_arrival(name);
            continue;
        }
        Similar similar = {0};
        for (int i = 0; i < result->found.manga.title_count; i++)
            names_add_similar(&similar, result->found.manga.titles[i].name, result->site->name);
        for (int i = 0; i < similar.count; i++)
            if (remove_is_going(similar.folders[i], NULL))
                return; // it will not be there any more
        if (!similar.count) {
            add_new_arrival();
            continue;
        }
        arrivals.blocked = screen == &reader_screen || ui_menu_is_open();
        if (!arrivals.blocked)
            ask_about_arrival(&similar);
        else if (!arrivals.first->told)
            ui_say("You may have this manga already. There will be a question later", false);
        arrivals.first->told = true;
        return;
    }
}

static void take_look_up(DownloadResult *result)
{
    char text[256];
    if (result->error) {
        snprintf(text, sizeof text, "%s: %s", result->site->name, result->error);
        ui_say(text, false);
        return;
    }
    if (!result->manga) {
        Arrival *arrival = calloc(1, sizeof *arrival), **link = &arrivals.first;
        if (!arrival)
            return;
        arrival->result = *result;
        *result = (DownloadResult){0};
        while (*link)
            link = &(*link)->next;
        *link = arrival;
        return;
    }
    store_sync(result->manga, &result->found.manga, result->refresh);
    names_changed();
    tags_changed();
    publications_load();
    const Book *book = book_update();
    if (book->title && strcmp(book->title, result->manga) == 0)
        book_reload();
    if (result->added)
        library_rescan();
    if (!result->asked_for_new)
        snprintf(text, sizeof text, "Got the list of chapters from %s", result->site->name);
    else
        snprintf(text, sizeof text, result->added ? "Added %.180s"
                                                  : "%.180s was in your library already",
                 library_name(result->manga));
    ui_say(text, false);
    // Somebody who has gone on to something else stays there.
    if (result->asked_for_new && open_added)
        app_show_manga(result->manga);
}

static void take_downloads(void)
{
    DownloadResult result;
    while (download_take(&result)) {
        if (result.chapter && result.error) {
            store_remove_download(result.manga, result.chapter);
        } else if (result.chapter) {
            store_downloaded(result.manga, result.chapter, result.offer);
            book_add_pages(result.manga, result.chapter, result.pages, result.offer);
            library_reload(result.manga);
            recent_load(); // there may be something to go on with now
            publications_load();
        } else {
            take_look_up(&result);
        }
        download_free(&result);
    }
}

// Goes on with what was left when the program ended the last time.
static void resume_downloads(void)
{
    StoredDownloads left;
    if (!store_take_downloads(&left))
        return;
    int count = 0;
    for (int i = 0; i < left.count; i++) {
        const StoredDownload *l = &left.items[i];
        if (remove_is_going(l->manga, NULL))
            continue;
        count += download_chapter(l->manga, l->chapter, l->site, l->url, l->offer);
    }
    store_free_downloads(&left);
    char text[80];
    snprintf(text, sizeof text, count == 1 ? "Going on with %d download"
                                           : "Going on with %d downloads", count);
    if (count)
        ui_say(text, false);
}

// ---------------------------------------------------------------- Deleting

void app_remove(const char *manga, const char *chapter)
{
    if (chapter && !chapter[0])
        chapter = NULL;
    if (chapter)
        download_cancel(manga, chapter); // it may have failed before
    else
        download_forget(manga);
    store_remove_download(manga, chapter);
    remove_add(manga, chapter);
    const Book *book = book_update();
    if (!chapter && book->title && strcmp(book->title, manga) == 0)
        app_leave_manga();
    plat_request_redraw();
}

bool app_can_download_again(void)
{
    const Book *book = book_update();
    if (book->reading < 0 || !book->damaged || !book->online || again.chapter[0])
        return false;
    // Only what the app has downloaded itself: then the offer is known. Without a folder of its
    // own, it would be the whole manga that goes.
    const Chapter *chapter = &book->chapters[book->reading];
    return chapter->path && chapter->name[0] && !chapter->archive && chapter->offer &&
           !remove_is_going(book->title, chapter->name);
}

void app_download_again(void)
{
    if (!app_can_download_again())
        return;
    const Book *book = book_update();
    const Chapter *chapter = &book->chapters[book->reading];
    snprintf(again.manga, sizeof again.manga, "%s", book->title);
    snprintf(again.chapter, sizeof again.chapter, "%s", chapter->name);
    snprintf(again.site, sizeof again.site, "%s", book->stored.sources[book->online->source].site);
    snprintf(again.url, sizeof again.url, "%s", book->online->url);
    again.offer = book->online->id;
    app_remove(again.manga, again.chapter);
    store_add_download(again.manga, again.chapter, again.offer); // also if the app closes now
}

// Returns whether this was the copy to replace.
static bool replace_removed(const Removal *removal)
{
    if (!again.chapter[0] || !removal->chapter || strcmp(removal->manga, again.manga) != 0 ||
        strcmp(removal->chapter, again.chapter) != 0)
        return false;
    bool ok = !removal->error || removal->error == remove_not_there;
    if (ok) {
        book_remove_pages(again.manga, again.chapter);
        library_reload(again.manga);
        download_chapter(again.manga, again.chapter, again.site, again.url, again.offer);
    } else {
        store_remove_download(again.manga, again.chapter);
    }
    again.chapter[0] = 0;
    return ok;
}

static void after_removal(const Removal *removal)
{
    if (replace_removed(removal))
        return;
    const char *manga = removal->manga, *chapter = removal->chapter;
    const char *name = chapter ? chapter : library_name(manga);
    char text[256];
    if (removal->error)
        snprintf(text, sizeof text, "%.120s was not deleted: %s", name, removal->error);
    else
        snprintf(text, sizeof text, "Moved %.180s to %s", name, trash_name);
    ui_say(text, false);
    if (removal->error) {
        if (!chapter)
            library_rescan(); // to show what is there
        return;
    }
    if (!chapter) {
        download_forget(manga); // what has failed in the meantime
        library_remove(manga);
        names_changed();
        news_load();
        return;
    }
    const Book *book = book_update();
    if (screen == &reader_screen && book->reading >= 0 && strcmp(book->title, manga) == 0 &&
        strcmp(book->chapters[book->reading].name, chapter) == 0) {
        reader_view_close();
        app_show_manga(NULL);
    }
    book_remove_pages(manga, chapter);
    library_reload(manga);
    publications_load();
}

static void take_removals(bool show_it)
{
    Removal removal;
    while (remove_take(&removal)) {
        if (!removal.error && !removal.chapter)
            store_removed(removal.manga);
        if (show_it)
            after_removal(&removal);
        remove_free(&removal);
    }
}

// ---------------------------------------------------------------- Library

static void open_library(char *path) // which is ours from now on
{
    folder = path;
    library_start(folder);
    store_start(folder);
    download_start(folder);
    remove_start(folder);
    updates_start();
}

static void load_stored(void)
{
    store_load_names(CHOSEN_NAMES);
    news_load();
    recent_load();
    publications_load();
    if (!pretend)
        store_load_downloads();
}

// Saves everything.
static void close_library(void)
{
    updates_stop();
    telling = false;
    download_stop();
    DownloadResult result;
    while (download_take(&result)) {
        if (result.chapter && result.error)
            store_remove_download(result.manga, result.chapter);
        else if (result.chapter)
            store_downloaded(result.manga, result.chapter, result.offer);
        else if (!result.error && result.manga)
            store_sync(result.manga, &result.found.manga, result.refresh);
        download_free(&result);
    }
    while (arrivals.first)
        drop_arrival();
    arrivals.answer = -1;
    ui_stop_asking();
    remove_stop();
    take_removals(false);
    again.chapter[0] = 0;
    book_stop();
    names_stop();
    news_stop();
    publications_stop();
    recent_stop();
    tags_stop();
    store_stop();
    library_stop();
    free(folder);
    folder = NULL;
}

const char *app_use_library(const char *typed)
{
    bool usual = !typed[strspn(typed, " ")];
    char *path = usual ? fs_default_library() : fs_typed_folder(typed);
    Settings settings = *settings_get();
    if (!path)
        return "Type the full path, such as ~/Manga";
    if (!usual && strlen(path) >= sizeof settings.library) {
        free(path);
        return "That is too long for a folder";
    }
    fs_make_dirs(path);
    FsList list;
    if (!fs_list(path, &list)) {
        free(path);
        return "This folder cannot be opened, or made";
    }
    fs_list_free(&list);
    snprintf(settings.library, sizeof settings.library, "%s", usual ? "" : path);
    settings_set(settings);
    if (strcmp(path, library_path()) != 0) {
        close_library();
        open_library(path);
        load_stored();
        library_view_reset();
        tags_view_reset();
        char text[256];
        snprintf(text, sizeof text, "Your library is now %.200s", path);
        ui_say(text, false);
    } else {
        free(path);
    }
    app_show_library();
    return NULL;
}

// ---------------------------------------------------------------- Screens

static SidebarItem current_item(void)
{
    const Screen *place = screen == &detail_screen ? manga_from : screen;
    return place == &search_screen                             ? SIDE_SEARCH
           : place == &tags_screen || place == &tag_screen ? SIDE_TAGS
           : place == &settings_screen                     ? SIDE_SETTINGS : SIDE_LIBRARY;
}

static void go_to(SidebarItem item)
{
    if (item == current_item() && screen != &detail_screen && screen != &tag_screen &&
        !(screen == &search_screen && search_view_is_for_open_manga()))
        return; // already there
    close_book();
    if (item == SIDE_LIBRARY)
        app_show_library();
    else if (item == SIDE_SEARCH)
        app_show_search(NULL, false);
    else if (item == SIDE_TAGS)
        app_show_tags();
    else
        app_show_settings();
}

static void move_quads(DrawList *list, int first, float x, float y)
{
    for (int i = first; (x != 0 || y != 0) && i < list->count; i++) {
        list->quads[i].x += x;
        list->quads[i].y += y;
    }
}

// The screen gets what is next to the sidebar, and does not have to know about it. Neither
// has to know which one is on the left. The reader gets what is below the title bar. The other
// screens have some room at the top anyway, and what scrolls there can be seen behind it.
static void draw_screen(DrawList *list, float dt)
{
    const Screen *drawn = screen;
    float side = screen == &reader_screen ? 0 : sidebar_width(list);
    float screen_x = theme.sidebar_right ? 0 : side;
    float side_x = theme.sidebar_right ? (float)list->width - side : 0;
    int lower = screen == &reader_screen ? list->title_bar : 0;
    above = (float)lower;
    list->width -= (int)side;
    list->height -= lower;
    ui.pointer_x -= screen_x;
    ui.pointer_y -= (float)lower;
    screen->draw(list, dt);
    if (screen == drawn)
        ui_draw_message(list, side > 0 ? 24 : 110); // above what the reader has there
    list->width += (int)side;
    list->height += lower;
    ui.pointer_x += screen_x;
    ui.pointer_y += (float)lower;
    move_quads(list, 0, screen_x, (float)lower);
    if (side <= 0 || screen != drawn)
        return;
    int first = list->count;
    ui.pointer_x -= side_x;
    int item = sidebar_draw(list, current_item());
    ui.pointer_x += side_x;
    move_quads(list, first, side_x, 0);
    if (item >= 0)
        go_to((SidebarItem)item);
}

static void draw_news(DrawList *list)
{
    const char *manga = NULL;
    NewsAction action = news_draw(list, &manga);
    if (action == NEWS_OPEN) {
        app_show_manga(manga);
    } else if (action == NEWS_DOWNLOAD) {
        int count = news_download();
        char text[80];
        snprintf(text, sizeof text, count == 1 ? "Downloading %d chapter"
                                               : "Downloading %d chapters", count);
        ui_say(text, false);
        news_told();
    } else if (action == NEWS_CLOSE) {
        news_told();
    }
}

void app_draw(DrawList *list)
{
    config_update();
    take_chosen_names();
    publications_update();
    resume_downloads();
    take_downloads();
    take_removals(true);
    sort_arrivals();
    follow_updates();
    read_on();
    const Screen *drawn;
    int pages;
    do { // again if a click has led to another screen, or to another chapter
        drawn = screen;
        pages = book_pages_serial();
        list->count = list->upcoming_count = 0;
        text_begin_frame();
        float dt = ui_begin();
        bool asking = ui_is_asking(), clicked = ui.clicked;
        // The panel lies on top of the screen, which must not feel the pointer through it. It
        // does not get in the way of reading.
        Quad panel = {0};
        if (screen != &reader_screen && !asking && !ui_menu_is_open())
            panel = news_panel(list);
        bool pointer = ui.has_pointer, on_panel = ui_hover(panel.x, panel.y, panel.w, panel.h);
        ui.clicked = clicked && !asking && !on_panel;
        ui.has_pointer = pointer && !on_panel;
        draw_screen(list, dt);
        ui.has_pointer = pointer;
        if (panel.w > 0 && screen == drawn && !ui_menu_is_open()) {
            ui.clicked = clicked && on_panel;
            draw_news(list);
        }
        if (asking && screen == drawn) {
            ui.clicked = clicked;
            arrivals.answer = ui_draw_question(list);
            if (arrivals.answer >= 0)
                plat_request_redraw();
        }
        ui_end();
    } while (screen != drawn || book_pages_serial() != pages);
    share_connection(); // now that it is known which pages are needed
    list->system_glass = theme.glass != PANEL_APPLE_GLASS ? SYSTEM_GLASS_NONE
                         : theme.apple_glass_clear        ? SYSTEM_GLASS_CLEAR
                                                          : SYSTEM_GLASS_REGULAR;
    list->system_tint = theme.apple_glass_tint / 100;
    if (arrivals.blocked && screen != &reader_screen && !ui_menu_is_open())
        plat_request_redraw(); // now there is room for the question
    // Opening the database while the first frame is on its way would make it late.
    if (++frames == 1)
        plat_request_redraw();
    else if (frames == 2)
        load_stored();
    else
        frames = 3;
}

static void send_event(Event event)
{
    float lower = screen == &reader_screen ? above : 0;
    event.y -= lower;
    if (event.type == EVENT_CLICK && event.y < 0)
        return; // on the title bar
    ui.pointer_y -= lower;
    screen->event(&event);
    ui.pointer_y += lower;
}

void app_event(const Event *event)
{
    // The second half of a double click is not meant for the screen that the
    // first half has opened.
    if (event->type == EVENT_CLICK && plat_now_ns() - switched < DOUBLE_CLICK_NS)
        return;
    ui_event(event);
    if (event->touch && ui.ignore_tap &&
        (event->type == EVENT_CLICK || event->type == EVENT_RELEASE))
        return;
    if (ui_is_asking()) {
        ui_question_event(event);
        return;
    }
    Event changed = *event;
    if (event->type == EVENT_KEY && event->key == KEY_BACKSPACE && !screen->types)
        changed.key = KEY_BACK;
    event = &changed;
    if (event->type == EVENT_KEY && event->key == KEY_BACK && screen == &library_screen &&
        !ui_menu_is_open() && news_waiting()) {
        news_told(); // there is nowhere else to go back to
        return;
    }
    if (event->type == EVENT_PASTE)
        on_paste(event);
    else if (!ui_menu_event(event))
        send_event(changed);
}

void app_pretend(void)
{
    pretend = true;
    store_pretend();
}

void app_start(const char *library_path)
{
    config_start();
    size_t size = strlen(library_path) + 1;
    char *path = malloc(size);
    if (path)
        open_library(memcpy(path, library_path, size));
}

void app_stop(void)
{
    if (screen == &reader_screen)
        reader_view_close();
    text_stop();
    search_stop();
    close_library();
    config_stop();
    screen = &library_screen;
    frames = 0;
    above = 0;
    plat_text_input(false);
}
