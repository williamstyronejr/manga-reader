#include "detail_view.h"
#include "app.h"
#include "book.h"
#include "download.h"
#include "language.h"
#include "library.h"
#include "remove.h"
#include "settings.h"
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
#define OTHER_NAMES 22.0f // the line with these, if there are any
#define STATE 134.0f // room for draw_state...
#define DELETE_WIDTH 30.0f // ...and the button next to it
#define ROOMY 400.0f // rows narrower than this do not have that button

enum { MAX_ITEMS = 100 }; // in a menu

typedef enum {
    MENU_LANGUAGE,
    MENU_SOURCE,
    MENU_TITLE,
    MENU_DELETE,
    MENU_REMOVE_SOURCE,
    // Those of one chapter.
    MENU_CHAPTER,
    MENU_DELETE_CHAPTER,
} Menu;

static struct {
    Scroll scroll;
    int selected; // -1: none
    int pointed;  // the row whose buttons were visible in the last frame, counted from 1
    bool show_selected;
    float fade; // of the cover
    Menu menu;  // which one, if one is open
    int menu_chapter;
    char menu_name[1024]; // of that chapter
    bool ask_delete; // for the selected chapter, once it is in view
    bool all_tags; // also those that take more than two rows

    // From the last frame, for events.
    float height, list_top;
    int count;
    int next; // chapter to go on with, or -1
    Quad buttons[4]; // up to MENU_DELETE; no width: not there
} v = {.selected = -1};

void detail_view_reset(void)
{
    memset(&v, 0, sizeof v);
    v.selected = v.next = -1;
    v.fade = 1; // usually the library has just shown the same cover
}

static void open_chapter_menu(const Book *book, Menu menu, int index, float x, float y, float w,
                              float h)
{
    v.menu = menu;
    v.menu_chapter = index;
    snprintf(v.menu_name, sizeof v.menu_name, "%s", book->chapters[index].name);
    ui_menu_open(x, y, w, h);
}

static bool can_delete(const Book *book, int index)
{
    return book->chapters[index].path && !remove_is_going(book->title, book->chapters[index].name);
}

// Chapters without a number are at the end of the book. They stay there, unless there are
// no others.
static int count_numbered(const Book *book)
{
    int count = 0;
    while (count < book->chapter_count && book->chapters[count].number >= 0)
        count++;
    return count ? count : book->chapter_count;
}

// Which chapter is in this row of the list, and the other way around. The book itself
// always has them in the order they are read.
static int swap_order(const Book *book, int index)
{
    int numbered = settings_get()->last_first ? count_numbered(book) : 0;
    return index >= 0 && index < numbered ? numbered - 1 - index : index;
}

static void turn_order(void)
{
    Settings settings = *settings_get();
    settings.last_first = !settings.last_first;
    settings_set(settings);
    v.show_selected = v.selected >= 0;
    plat_request_redraw(); // part of the screen may have been drawn already
}

static void stop_download(const Book *book, const char *chapter) // NULL: all of them
{
    download_cancel(book->title, chapter);
    store_remove_download(book->title, chapter);
}

static void download(const Book *book, int index)
{
    const Chapter *chapter = &book->chapters[index];
    if (chapter->path || !chapter->offer)
        return;
    DownloadState state = download_info(book->title, chapter->name).state;
    if (state == DOWNLOAD_WAITING || state == DOWNLOAD_RUNNING)
        return;
    const char *site = book->stored.sources[chapter->offer->source].site;
    if (download_chapter(book->title, chapter->name, site, chapter->offer->url,
                         chapter->offer->id)) {
        store_add_download(book->title, chapter->name, chapter->offer->id);
        return;
    }
    char text[160];
    snprintf(text, sizeof text, "Chapters cannot be downloaded from %.100s", site);
    ui_say(text, false);
}

// To read it, or if it is not on disk, to download it. Returns whether another
// screen shows now.
static bool open_chapter(const Book *book, int index)
{
    if (index < 0 || index >= book->chapter_count)
        return false;
    if (remove_is_going(book->title, book->chapters[index].name))
        return false;
    if (!book->chapters[index].path) {
        download(book, index);
        return false;
    }
    app_show_chapter(index);
    return true;
}

static Image *find_cover(const Book *book, float dt)
{
    Library *library = library_update();
    Manga *manga = library_find(book->title);
    if (!manga)
        return NULL;
    // Only this cover matters now. The others stay, for when we go back.
    int index = (int)(manga - library->manga);
    library_want(NULL, index, index + 1, 0, library->count);
    if (!manga->cover.width) {
        v.fade = 0;
        return NULL;
    }
    v.fade = ui_approach(v.fade, 1, 10, dt, 0.01f);
    return &manga->cover;
}

// The button that goes on reading, and below it, where. In logical units.
static bool draw_continue(DrawList *list, const Book *book, float x, float y, float w)
{
    bool started;
    v.next = book->listed ? book_next(book, &started) : -1;
    if (!book->listed || book->chapter_count == 0)
        return false;
    float s = list->scale, h = roundf(40 * s);
    x = roundf(x * s);
    y = roundf(y * s);
    w = roundf(w * s);
    if (v.next < 0) {
        text_draw(list, "You have read everything", x, y + 18 * s, 13 * s, theme.text_dim, w);
        return false;
    }
    const Chapter *chapter = &book->chapters[v.next];
    const char *text = started ? "Continue" : "Start reading";
    if (!chapter->path) {
        DownloadInfo info = download_info(book->title, chapter->name);
        if (info.state == DOWNLOAD_WAITING || info.state == DOWNLOAD_RUNNING) {
            text_draw(list, "Downloading", x, y + 18 * s, 13 * s, theme.accent, w);
            text_draw(list, chapter->title, x, y + 38 * s, 13 * s, theme.text_dim, w);
            return false;
        }
        text = started ? "Download next" : "Download first";
        started = true; // to show which
    }
    bool hover = ui_hover(x, y, w, h);
    draw_quad(list, (Quad){.x = x, .y = y, .w = w, .h = h, .radius = theme_radius(9 * s),
                           .color = hover ? theme.accent_hover : theme.accent});
    text_draw(list, text, x + (w - text_width(text, 15 * s)) / 2, ui_baseline(y, h, 15 * s),
              15 * s, theme.accent_text, 0);
    if (started)
        text_draw(list, chapter->title, x, y + h + 22 * s, 13 * s, theme.text_dim, w);
    return ui_clicked(x, y, w, h);
}

// A small trash can around this point.
static void draw_can(DrawList *list, float x, float y, uint32_t color)
{
    float s = list->scale, line = fmaxf(roundf(1.5f * s), 1);
    x = roundf(x);
    y = roundf(y);
    float half = roundf(6 * s), top = y - roundf(5 * s);
    draw_quad(list, (Quad){.x = x - roundf(2 * s), .y = top - line, .w = 2 * roundf(2 * s),
                           .h = line, .color = color});
    draw_quad(list, (Quad){.x = x - half, .y = top, .w = 2 * half, .h = line, .color = color});
    float in = half - roundf(1 * s), body = top + 2 * line;
    draw_quad(list, (Quad){.x = x - in, .y = body, .w = 2 * in, .h = roundf(9 * s),
                           .radius = 2 * s, .color = color});
}

// The right end of a row: how far the user is, or while the pointer is there, buttons to
// change it and to delete the chapter. Returns its width.
static float draw_state(DrawList *list, const Book *book, int index, float right, float y, float h,
                        bool row_hover, bool roomy)
{
    const Chapter *chapter = &book->chapters[index];
    const Progress *progress = &chapter->progress;
    float s = list->scale, size = 13 * s;
    char text[48] = "";
    uint32_t color = theme.text_dim;
    DownloadInfo info = chapter->path ? (DownloadInfo){0}
                                      : download_info(book->title, chapter->name);
    bool loading = info.state == DOWNLOAD_WAITING || info.state == DOWNLOAD_RUNNING;
    bool failed = info.state == DOWNLOAD_FAILED;
    bool going = remove_is_going(book->title, chapter->name);
    if (going) {
        snprintf(text, sizeof text, "Deleting");
    } else if (failed) {
        snprintf(text, sizeof text, "Failed, try again");
        color = theme.error;
    } else if (info.total > 0) {
        snprintf(text, sizeof text, "Page %d of %d", info.done, info.total);
        color = theme.accent;
    } else if (loading) {
        snprintf(text, sizeof text, info.state == DOWNLOAD_RUNNING ? "Starting" : "Waiting");
        color = theme.accent;
    } else if ((progress->page > 0 || progress->place > 0) && chapter->pages > 0) {
        snprintf(text, sizeof text, "Page %d of %d", progress->page + 1, chapter->pages);
        color = theme.accent;
    } else if (progress->read) {
        snprintf(text, sizeof text, "Read");
    } else if (!chapter->path) {
        snprintf(text, sizeof text, "Not downloaded");
    } else if (chapter->pages >= 0) {
        snprintf(text, sizeof text, chapter->pages == 1 ? "%d page" : "%d pages", chapter->pages);
    }
    if (row_hover && !going) {
        float w = text_width("Mark as unread", size) + 24 * s;
        float x = right - w;
        if (ui_clicked(x, y, w, h)) {
            if (loading || failed)
                stop_download(book, chapter->name);
            else
                book_mark(index, !progress->read);
            ui.clicked = false; // or it would open the chapter
            plat_request_redraw(); // what is above has already been drawn
        }
        const char *action = failed           ? "Stop trying"
                             : loading        ? "Stop"
                             : progress->read ? "Mark as unread" : "Mark as read";
        bool hover = ui_hover(x, y, w, h);
        if (hover)
            draw_quad(list, (Quad){.x = x, .y = y + 6 * s, .w = w, .h = h - 12 * s,
                                   .radius = theme_radius(6 * s), .color = theme.card_hover});
        text_draw(list, action, right - 12 * s - text_width(action, size), ui_baseline(y, h, size),
                  size, hover ? theme.text : theme.text_dim, 0);
        if (!roomy || !chapter->path)
            return w;
        float can = roundf(DELETE_WIDTH * s);
        x = roundf(x - can);
        hover = ui_hover(x, y, can, h);
        if (hover)
            draw_quad(list, (Quad){.x = x, .y = y + 6 * s, .w = can, .h = h - 12 * s,
                                   .radius = theme_radius(6 * s), .color = theme.card_hover});
        draw_can(list, x + can / 2, y + h / 2, hover ? theme.text : theme.text_dim);
        if (ui_clicked(x, y, can, h))
            open_chapter_menu(book, MENU_DELETE_CHAPTER, index, x, y + 6 * s, can, h - 12 * s);
        return w + can;
    }
    float w = text_width(text, size);
    text_draw(list, text, right - 12 * s - w, ui_baseline(y, h, size), size, color, 0);
    return w + 12 * s;
}

// The site that a chapter is from. Where there is a choice, a button to change it.
// Returns whether that was clicked.
static bool draw_offer(DrawList *list, const Book *book, int index, float right, float y, float h,
                       float room, bool row_hover, float *w)
{
    const Chapter *chapter = &book->chapters[index];
    *w = 0;
    if (!chapter->offer)
        return false;
    float s = list->scale, size = 13 * s;
    char site[160];
    snprintf(site, sizeof site, chapter->offer->team[0] ? "%s \xC2\xB7 %s" : "%s%s",
             book->stored.sources[chapter->offer->source].site, chapter->offer->team);
    float text_w = fminf(text_width(site, size), room);
    *w = text_w + 24 * s;
    float x = right - *w;
    bool choice = !chapter->path && chapter->offer_count > 1;
    bool hover = choice && ui_hover(x, y, *w, h);
    if (choice && row_hover)
        draw_quad(list, (Quad){.x = x, .y = y + 6 * s, .w = *w, .h = h - 12 * s, .radius = theme_radius(6 * s),
                               .color = hover ? theme.card_active : theme.card_selected});
    // Brighter if the user has chosen it for this chapter.
    bool chosen = !chapter->path && chapter->offer->id == book_choice(index);
    text_draw(list, site, x + 12 * s, ui_baseline(y, h, size), size,
              hover ? theme.text : chosen ? theme.text_normal : theme.text_dim, text_w + 1);
    if (!choice || !ui_clicked(x, y, *w, h))
        return false;
    open_chapter_menu(book, MENU_CHAPTER, index, x, y + 6 * s, *w, h - 12 * s);
    return true;
}

// Rows of tags, as many as there is room for in two. Returns their height; all of
// this is in physical pixels.
static float draw_tags(DrawList *list, const Book *book, float left, float y, float room,
                       const char **clicked)
{
    float s = list->scale, h = roundf(24 * s), gap = roundf(6 * s), size = 12 * s;
    float x = left, bottom = 0, more = text_width("+99", size) + 18 * s;
    int row = 0;
    for (int i = 0; i < book->stored.tag_count; i++) {
        const char *tag = book->stored.tags[i];
        bool is_rest = false;
        char rest[16];
        float w = roundf(fminf(text_width(tag, size) + 18 * s, room));
        bool last = i == book->stored.tag_count - 1;
        if (x > left && x + w + (row && !last && !v.all_tags ? gap + more : 0) > left + room) {
            if (row && !v.all_tags) {
                is_rest = true;
                snprintf(rest, sizeof rest, "+%d", book->stored.tag_count - i);
                tag = rest;
                w = roundf(text_width(tag, size) + 18 * s);
                i = book->stored.tag_count;
            } else {
                row++;
                x = left;
                y += h + gap;
            }
        }
        bool hover = ui_hover(x, y, w, h);
        draw_quad(list, (Quad){.x = x, .y = y, .w = w, .h = h, .radius = h / 2,
                               .color = hover ? theme.card_hover : theme.card});
        text_draw(list, tag, x + 9 * s, ui_baseline(y, h, size), size,
                  hover ? theme.text : theme.text_normal, w - 17 * s);
        if (ui_clicked(x, y, w, h) && is_rest) {
            v.all_tags = true;
            plat_request_redraw();
        } else if (ui_clicked(x, y, w, h)) {
            *clicked = tag;
        }
        x += w + gap;
        bottom = (float)(row + 1) * (h + gap) + gap;
    }
    return bottom;
}

// Where the next button goes: after the last one, or into a new row. In physical pixels.
typedef struct {
    float x, y, left, room, scale;
} Place;

static Quad place(Place *next, float w)
{
    float s = next->scale, gap = roundf(8 * s), h = roundf(MENU_BUTTON * s);
    if (next->x > next->left && next->x + w > next->left + next->room) {
        next->x = next->left;
        next->y += h + gap;
    }
    Quad box = {.x = next->x, .y = next->y, .w = w, .h = h};
    next->x += w + gap;
    return box;
}

static bool has_other_names(const Book *book, const char *name)
{
    bool found = strcmp(name, book->title) != 0;
    for (int i = 0; i < book->stored.title_count && !found; i++)
        found = strcmp(book->stored.titles[i].name, name) != 0;
    return found;
}

static void open_title_menu(void)
{
    const Quad *box = &v.buttons[MENU_TITLE];
    v.menu = MENU_TITLE;
    ui_menu_open(box->x, box->y, box->w, box->h);
}

// Under which other names it is known, as many as there is room for. A click shows all of
// them, to choose one. In physical pixels; `y` is the baseline.
static void draw_other_names(DrawList *list, const Book *book, const char *name, float x, float y,
                             float room)
{
    static const char arrow[] = "\xE2\x8C\x84";
    float s = list->scale, size = 14 * s, arrow_w = text_width(arrow, size) + 8 * s;
    char text[1000] = "Other titles";
    size_t used = 0;
    // The name of the folder comes last.
    for (int i = 0; i <= book->stored.title_count; i++) {
        bool folder = i == book->stored.title_count;
        const char *other = folder ? book->title : book->stored.titles[i].name;
        bool known = strcmp(other, name) == 0;
        for (int k = 0; folder && k < i && !known; k++)
            known = strcmp(book->stored.titles[k].name, other) == 0;
        if (known || !text_is_known(other) || used + strlen(other) + 20 > sizeof text)
            continue;
        used += (size_t)snprintf(text + used, sizeof text - used, "%s%s",
                                 used ? ", " : "Also known as ", other);
        if (text_width(text, size) > room)
            break; // nor does it look for letters that nobody sees
    }
    float w = fminf(text_width(text, size), fmaxf(room - arrow_w, 1)) + arrow_w;
    Quad box = {.x = x - 8 * s, .y = y - 17 * s, .w = w + 16 * s, .h = 24 * s, .radius = theme_radius(6 * s),
                .color = theme.card};
    v.buttons[MENU_TITLE] = box;
    bool hover = ui_hover(box.x, box.y, box.w, box.h);
    if (hover)
        draw_quad(list, box);
    uint32_t color = hover ? theme.text : theme.text_dim;
    text_draw(list, text, x, y, size, color, w - arrow_w + 1);
    text_draw(list, arrow, x + w - arrow_w + 8 * s, y, size, color, 0);
    if (ui_clicked(box.x, box.y, box.w, box.h))
        open_title_menu();
}

// What to look for: the language, and the site to prefer; and what to do with all of it.
// Returns the height.
static float draw_buttons(DrawList *list, const Book *book, float left, float y, float room)
{
    if (!book->listed)
        return 0;
    float s = list->scale;
    Place next = {left, y, left, room, s};
    int missing = 0;
    for (int i = 0; i < book->chapter_count; i++)
        missing += !book->chapters[i].path;
    bool busy = download_busy(book->title);
    const char *const labels[] = {"Language", "Source"};
    bool only_here = book->stored.source_count == 0; // there is just what is on disk
    const char *const values[] = {language_name(book->language),
                                  only_here ? "" : book->stored.sources[book->source].site};
    for (int i = 0; i < 2 && !only_here; i++) {
        Quad box = v.buttons[i] = place(&next, ui_menu_button_width(labels[i], values[i], s));
        if (ui_menu_button(list, labels[i], values[i], box.x, box.y)) {
            v.menu = (Menu)i;
            ui_menu_open(box.x, box.y, box.w, box.h);
        }
    }
    const char *text = only_here ? "Find more chapters"
                       : busy    ? "Stop downloading"
                       : missing ? "Download all" : NULL;
    if (text) {
        Quad box = place(&next, ui_button_width(text, s));
        bool clicked = ui_button(list, text, box.x, box.y);
        if (clicked && only_here) {
            app_show_search(library_name(book->title), true);
            return 0;
        }
        if (clicked) {
            if (busy)
                stop_download(book, NULL);
            for (int i = 0; !busy && i < book->chapter_count; i++)
                download(book, i);
            plat_request_redraw();
        }
    }
    Quad box = v.buttons[MENU_DELETE] = place(&next, ui_button_width("Delete", s));
    if (ui_button(list, "Delete", box.x, box.y)) {
        v.menu = MENU_DELETE;
        ui_menu_open(box.x, box.y, box.w, box.h);
    }
    return next.y - y + box.h + 2 * roundf(8 * s);
}

// By what the chapters are sorted, with an arrow for the order. A click turns it around.
// Ends at `right`; returns the width. In physical pixels; `y` is the baseline.
static float draw_order(DrawList *list, const Book *book, float right, float y)
{
    if (!book->listed || book->chapter_count < 2)
        return 0;
    float s = list->scale, size = 14 * s;
    const char *text = settings_get()->last_first ? "Number \xE2\x86\x93"
                                                  : "Number \xE2\x86\x91";
    float w = roundf(text_width(text, size)), pad = 8 * s;
    Quad box = {.x = roundf(right - w) - pad, .y = y - 17 * s, .w = w + 2 * pad, .h = 24 * s,
                .radius = theme_radius(6 * s), .color = theme.card};
    bool hover = ui_hover(box.x, box.y, box.w, box.h);
    if (hover)
        draw_quad(list, box);
    text_draw(list, text, box.x + pad, y, size, hover ? theme.text : theme.text_normal, 0);
    if (ui_clicked(box.x, box.y, box.w, box.h))
        turn_order();
    return box.w + pad;
}

static const char *title_language(const char *code)
{
    size_t length = strlen(code);
    if (strcmp(code, "ja-ro") == 0)
        return "Japanese, in Latin letters";
    if (length > 3 && strcmp(code + length - 3, "-ro") == 0)
        return "In Latin letters";
    return language_name(code);
}

static void draw_title_menu(DrawList *list, const Book *book)
{
    const StoredManga *stored = &book->stored;
    const char *name = library_name(book->title);
    MenuItem items[MAX_ITEMS] = {{book->title, "Name of the folder", false}};
    int count = 1;
    bool found = strcmp(name, book->title) == 0;
    items[0].checked = found;
    for (int i = 0; i < stored->title_count && count < MAX_ITEMS - 1; i++) {
        const SiteTitle *title = &stored->titles[i];
        if (strcmp(title->name, book->title) == 0)
            continue;
        bool checked = strcmp(title->name, name) == 0;
        found = found || checked;
        items[count++] = (MenuItem){title->name, title_language(title->language), checked};
    }
    if (!found) // the sites have changed it since
        items[count++] = (MenuItem){.text = name, .checked = true};
    int chosen = ui_menu(list, items, count);
    if (chosen >= 0)
        app_set_title(chosen ? items[chosen].text : "");
}

// Which one, and at the same time whether that is meant.
static void draw_remove_menu(DrawList *list, const Book *book)
{
    MenuItem items[MAX_ITEMS];
    char texts[MAX_ITEMS][80];
    int count = 0;
    for (; count < book->stored.source_count && count < MAX_ITEMS - 1; count++) {
        const Source *source = &book->stored.sources[count];
        snprintf(texts[count], sizeof texts[count], "Remove %.60s", source->site);
        items[count] = (MenuItem){.text = texts[count], .note = source->title};
    }
    items[count] = (MenuItem){.text = "Cancel"};
    int chosen = ui_menu(list, items, count + 1);
    if (chosen < 0 || chosen == count)
        return;
    v.selected = -1; // chapters may go
    app_remove_source(chosen);
}

static void draw_menu(DrawList *list, const Book *book)
{
    if (!ui_menu_is_open())
        return;
    // The list may have changed since.
    if (v.menu >= MENU_CHAPTER && (v.menu_chapter >= book->chapter_count ||
                                   strcmp(book->chapters[v.menu_chapter].name, v.menu_name) != 0 ||
                                   (v.menu == MENU_CHAPTER) !=
                                       !book->chapters[v.menu_chapter].path)) {
        ui_menu_close();
        return;
    }
    // Pages without a folder of their own are the whole manga.
    if (v.menu == MENU_DELETE || v.menu == MENU_DELETE_CHAPTER) {
        bool all = v.menu == MENU_DELETE || !v.menu_name[0];
        if (ui_delete_menu(list, all ? "this manga" : "this chapter"))
            app_remove(book->title, all ? NULL : book->chapters[v.menu_chapter].name);
        return;
    }
    if (v.menu == MENU_TITLE) {
        draw_title_menu(list, book);
        return;
    }
    if (v.menu == MENU_REMOVE_SOURCE) {
        draw_remove_menu(list, book);
        return;
    }
    MenuItem items[MAX_ITEMS];
    char notes[MAX_ITEMS][40], usual[64];
    const StoredManga *stored = &book->stored;
    const Chapter *chapter = v.menu == MENU_CHAPTER ? &book->chapters[v.menu_chapter] : NULL;
    int count = 0;
    if (v.menu == MENU_LANGUAGE) {
        snprintf(usual, sizeof usual, "Usual (%s)", language_name(settings_get()->language));
        items[count++] = (MenuItem){.text = usual, .checked = !stored->language[0]};
        for (int i = 0; i < stored->language_count && count < MAX_ITEMS; i++, count++) {
            const StoredLanguage *language = &stored->languages[i];
            snprintf(notes[count], sizeof notes[count],
                     language->chapters == 1 ? "%d chapter" : "%d chapters", language->chapters);
            items[count] = (MenuItem){language_name(language->code), notes[count],
                                      strcmp(language->code, stored->language) == 0};
        }
    } else if (v.menu == MENU_SOURCE) {
        // What the site calls it, because that may show that it is something else.
        for (int i = 0; i < stored->source_count && count < MAX_ITEMS; i++, count++)
            items[count] = (MenuItem){stored->sources[i].site, stored->sources[i].title,
                                      i == book->source};
        if (count < MAX_ITEMS - 2) {
            items[count++] = (MenuItem){.text = "Search for another"};
            items[count++] = (MenuItem){.text = "Add from copied link"};
            items[count++] = (MenuItem){.text = "Remove a source"};
        }
    } else {
        // Marked as chosen only if the user did that.
        bool any = false;
        for (int i = 0; i < chapter->offer_count && count < MAX_ITEMS - 1; i++) {
            const Offer *offer = chapter->offers[i];
            bool checked = offer->id == book_choice(v.menu_chapter);
            any = any || checked;
            items[++count] = (MenuItem){stored->sources[offer->source].site,
                                        offer->team[0] ? offer->team : NULL, checked};
        }
        items[0] = (MenuItem){.text = "Automatic", .checked = !any};
        count++;
    }
    int chosen = ui_menu(list, items, count);
    if (chosen < 0)
        return;
    if (v.menu == MENU_SOURCE && chosen >= stored->source_count) {
        const Quad *button = &v.buttons[MENU_SOURCE];
        if (chosen == stored->source_count) {
            app_show_search(library_name(book->title), true);
        } else if (chosen == stored->source_count + 1) {
            app_paste(true);
        } else {
            v.menu = MENU_REMOVE_SOURCE;
            ui_menu_open(button->x, button->y, button->w, button->h);
        }
        return;
    }
    if (v.menu != MENU_CHAPTER)
        v.selected = -1; // other chapters may come and go
    if (v.menu == MENU_LANGUAGE)
        book_set_language(chosen ? stored->languages[chosen - 1].code : "");
    else if (v.menu == MENU_SOURCE)
        book_set_source(chosen);
    else
        book_choose(v.menu_chapter, chosen ? chapter->offers[chosen - 1] : NULL);
    plat_request_redraw(); // what is above has already been drawn
}

static void describe(const Book *book, char *text, size_t size)
{
    text[0] = 0;
    if (!book->listed)
        return;
    int pages = 0, read = 0, here = 0;
    for (int i = 0; i < book->chapter_count; i++) {
        here += book->chapters[i].path != NULL;
        read += book->chapters[i].progress.read;
        if (book->chapters[i].pages < 0)
            pages = -1;
        if (pages >= 0)
            pages += book->chapters[i].pages;
    }
    int used = snprintf(text, size, book->chapter_count == 1 ? "%d chapter" : "%d chapters",
                        book->chapter_count);
    if (here < book->chapter_count)
        used += snprintf(text + used, size - (size_t)used, "  \xC2\xB7  %d downloaded", here);
    if (pages > 0)
        used += snprintf(text + used, size - (size_t)used,
                         pages == 1 ? "  \xC2\xB7  %d page" : "  \xC2\xB7  %d pages", pages);
    if (read > 0)
        snprintf(text + used, size - (size_t)used, "  \xC2\xB7  %d read", read);
}

void detail_view_draw(DrawList *list, float dt)
{
    list->background = theme.background;
    Book *book = book_update();
    if (!book->title) { // out of memory
        app_show_library();
        return;
    }
    Image *cover = find_cover(book, dt);
    const char *name = library_name(book->title); // which find_cover has brought up to date
    memset(v.buttons, 0, sizeof v.buttons);

    float s = list->scale, width = (float)list->width / s;
    v.height = (float)list->height / s;
    v.count = book->chapter_count;
    if (v.selected >= v.count)
        v.selected = v.count - 1;

    bool wide = width >= WIDE;
    float cover_w = wide ? 220 : 96, cover_h = cover_w * 1.5f;
    float text_left = MARGIN + cover_w + (wide ? 32 : 18);
    float list_left = wide ? text_left : MARGIN;
    float list_width = fminf(width - list_left - MARGIN, MAX_LIST);
    float list_top = v.list_top; // as of the last frame; what is above may still change it

    if (v.show_selected && v.selected >= 0) {
        int above = swap_order(book, v.selected);
        float top = list_top + (float)above * ROW;
        v.scroll.target = fminf(v.scroll.target, above ? top - ROW : 0);
        v.scroll.target = fmaxf(v.scroll.target, top + 2 * ROW - v.height);
    }
    v.show_selected = v.show_selected && !book->listed; // try again once they are known
    float limit = fmaxf(list_top + (float)v.count * ROW + MARGIN - v.height, 0);
    ui_scroll(&v.scroll, limit, dt);
    float offset = roundf(v.scroll.position * s);

    // In a wide window only the right column moves.
    float still = wide ? 0 : offset;
    float back_x = (MARGIN - 10) * s, back_y = 22 * s - still, back_h = 34 * s;
    char back_text[300];
    snprintf(back_text, sizeof back_text, "\xE2\x86\x90  %s", app_manga_is_from());
    float back_w = fminf(text_width(back_text, 14 * s), 240 * s) + 20 * s; // tags can be long
    bool back = ui_hover(back_x, back_y, back_w, back_h);
    if (back)
        draw_quad(list, (Quad){.x = back_x, .y = back_y, .w = back_w, .h = back_h,
                               .radius = theme_radius(8 * s), .color = theme.card});
    text_draw(list, back_text, back_x + 10 * s, ui_baseline(back_y, back_h, 14 * s),
              14 * s, back ? theme.text : theme.text_normal, back_w - 19 * s);
    if (ui_clicked(back_x, back_y, back_w, back_h)) {
        app_leave_manga();
        return;
    }

    ui_cover(list, (Quad){.x = roundf(MARGIN * s), .y = roundf(TOP * s) - still,
                          .w = roundf(cover_w * s), .h = roundf(cover_h * s), .radius = theme_radius(10 * s),
                          .color = theme.card},
             cover, v.fade, name);

    float names = has_other_names(book, name) ? OTHER_NAMES : 0;
    // Below the cover, or in a narrow window, next to it.
    bool go = wide ? draw_continue(list, book, MARGIN, TOP + cover_h + 18, cover_w)
                   : draw_continue(list, book, text_left, TOP + 72 + names - offset / s,
                                   fminf(width - text_left - MARGIN, 220));
    if (go) {
        app_show_chapter(v.next);
        return;
    }

    char about[128];
    describe(book, about, sizeof about);
    float room = (width - text_left - MARGIN) * s, x = roundf(text_left * s);
    text_draw(list, name, x, (TOP + 26) * s - offset, 28 * s, theme.text, room);
    if (names > 0)
        draw_other_names(list, book, name, x, (TOP + 51) * s - offset, room);
    float about_y = (TOP + 54 + names) * s - offset;
    // Above the right end of the list.
    float order_w = draw_order(list, book, fminf(x + room, (list_left + list_width) * s), about_y);
    text_draw(list, about, x, about_y, 14 * s, theme.text_dim, fmaxf(room - order_w, 1));

    float head_x = roundf(list_left * s), head_w = list_width * s;
    float head = roundf((wide ? TOP + 72 + names : TOP + cover_h + 18) * s);
    const char *tag = NULL;
    head += draw_tags(list, book, head_x, head - offset, head_w, &tag);
    if (tag) {
        app_show_tag(tag);
        return;
    }
    head += draw_buttons(list, book, head_x, head - offset, head_w);
    list_top = head / s + (wide ? 12 : 2);
    if (list_top != v.list_top)
        plat_request_redraw(); // to scroll by the right amount
    v.list_top = list_top;

    if (book->listed && v.count == 0) {
        char nothing[120] = "There is nothing to read in this folder yet";
        if (book->stored.source_count)
            snprintf(nothing, sizeof nothing, "There is nothing to download in %.40s%s",
                     language_name(book->language),
                     book->stored.language_count ? ", but in other languages" : "");
        text_draw(list, nothing, roundf(list_left * s), (list_top + 24) * s, 15 * s, theme.text_normal,
                  list_width * s);
    }

    float left = roundf((list_left - 12) * s), row_w = roundf((list_width + 24) * s);
    float top = roundf(list_top * s) - offset, row = roundf(ROW * s);
    int first = (int)fmaxf(floorf(-top / row), 0);
    bool roomy = row_w >= ROOMY * s;
    int pointed = v.pointed;
    v.pointed = 0;
    for (int k = first; k < v.count && top + (float)k * row < (float)list->height; k++) {
        int i = swap_order(book, k);
        const Chapter *chapter = &book->chapters[i];
        float y = top + (float)k * row;
        bool hover = ui_hover(left, y, row_w, row), selected = i == v.selected;
        if (hover || selected)
            draw_quad(list, (Quad){.x = left, .y = y + s, .w = row_w, .h = row - 2 * s,
                                   .radius = theme_radius(8 * s), .color = theme.card});
        if (selected)
            draw_quad(list, (Quad){.x = left, .y = y + 11 * s, .w = 3 * s, .h = row - 22 * s,
                                   .radius = 1.5f * s, .color = theme.accent});
        // A finger must not hit buttons that were not there before it.
        bool buttons = hover && (!ui.tapped || i + 1 == pointed);
        if (buttons)
            v.pointed = i + 1;
        float state_w = draw_state(list, book, i, left + row_w, y, row, buttons, roomy);
        float offer_w, state_room = fmaxf(state_w, (STATE + (roomy ? DELETE_WIDTH : 0)) * s);
        draw_offer(list, book, i, left + row_w - state_room, y, row,
                   fminf(row_w * 0.3f, 240 * s), hover, &offer_w);
        if (offer_w > 0)
            state_w = state_room + offer_w;
        if (selected && v.ask_delete && v.scroll.position == v.scroll.target) {
            v.ask_delete = false;
            if (can_delete(book, i))
                open_chapter_menu(book, MENU_DELETE_CHAPTER, i, left, y, 0, row);
        }
        if (ui_clicked(left, y, row_w, row)) {
            v.selected = i;
            if (open_chapter(book, i))
                return;
            plat_request_redraw(); // to show that it is selected
        }
        uint32_t color = hover || selected ? theme.text
                         : chapter->progress.read || !chapter->path ? theme.text_dim
                                                                    : theme.text_normal;
        char failed[300];
        const char *title = chapter->title;
        const char *error = chapter->path ? NULL : download_info(book->title, chapter->name).error;
        if (error) {
            snprintf(failed, sizeof failed, "%.150s - %s", title, error);
            title = failed;
        }
        text_draw(list, title, left + 12 * s, ui_baseline(y, row, 15 * s), 15 * s, color,
                  row_w - 36 * s - state_w);
    }
    ui_scroll_bar(list, &v.scroll, limit);
    draw_menu(list, book);
}

static void select_row(int row)
{
    if (v.count == 0)
        return;
    row = row < 0 ? 0 : row >= v.count ? v.count - 1 : row;
    v.selected = swap_order(book_update(), row);
    v.show_selected = true;
}

// Up or down from the one that is selected.
static void move_selection(int rows)
{
    select_row(swap_order(book_update(), v.selected) + rows);
}

void detail_view_event(const Event *event)
{
    ui_scroll_event(&v.scroll, event);
    if (event->type != EVENT_KEY)
        return;
    switch (event->key) {
    case KEY_UP:
        move_selection(-1);
        break;
    case KEY_DOWN:
        move_selection(1);
        break;
    case KEY_PAGE_UP:
        v.scroll.target -= v.height * 0.85f;
        break;
    case KEY_PAGE_DOWN:
        v.scroll.target += v.height * 0.85f;
        break;
    case KEY_HOME:
        select_row(0);
        break;
    case KEY_END:
        select_row(v.count - 1);
        break;
    case KEY_ENTER:
        if (v.count) {
            if (v.selected < 0 && v.next >= 0)
                detail_view_select(v.next);
            else if (v.selected < 0)
                select_row(0);
            open_chapter(book_update(), v.selected);
        }
        break;
    case KEY_L:
    case KEY_S: {
        Menu menu = event->key == KEY_L ? MENU_LANGUAGE : MENU_SOURCE;
        const Quad *button = &v.buttons[menu];
        const Book *book = book_update();
        if (menu == MENU_SOURCE && book->listed && book->stored.source_count == 0) {
            app_show_search(library_name(book->title), true);
            break;
        }
        if (button->w > 0 && button->y >= 0) {
            v.menu = menu;
            ui_menu_open(button->x, button->y, button->w, button->h);
        }
        break;
    }
    case KEY_O:
        if (v.count > 1)
            turn_order();
        break;
    case KEY_T:
        if (v.buttons[MENU_TITLE].w > 0 && v.buttons[MENU_TITLE].y >= 0)
            open_title_menu();
        break;
    case KEY_R: {
        const Book *book = book_update();
        if (v.selected >= 0 && v.selected < book->chapter_count)
            book_mark(v.selected, !book->chapters[v.selected].progress.read);
        break;
    }
    case KEY_DELETE: {
        const Quad *button = &v.buttons[MENU_DELETE];
        const Book *book = book_update();
        if (v.selected >= 0 && v.selected < book->chapter_count) {
            v.ask_delete = v.show_selected = can_delete(book, v.selected);
        } else if (button->w > 0 && button->y >= 0) {
            v.menu = MENU_DELETE;
            ui_menu_open(button->x, button->y, button->w, button->h);
        }
        break;
    }
    case KEY_BACK:
        app_leave_manga();
        break;
    case KEY_F5:
        app_refresh();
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
