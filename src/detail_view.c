#include "detail_view.h"
#include "app.h"
#include "book.h"
#include "download.h"
#include "extractor.h"
#include "language.h"
#include "library.h"
#include "publications.h"
#include "remove.h"
#include "settings.h"
#include "ui.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Logical units.
#define TOP 76.0f
#define ROW 46.0f
#define WIDE 640.0f // from here on, the cover gets a column of its own
#define MAX_LIST 900.0f
#define OTHER_NAMES 24.0f // the line with these, if there are any
#define STATE 134.0f // room for draw_state...
#define ICON_WIDTH 30.0f // ...and the button next to it, to download or to delete
#define LIST_TITLE 46.0f // above the chapters
#define GLOW 460.0f // how far down the colors of the cover reach
#define ROOMY 400.0f // rows narrower than this do not have the one to delete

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

// To read it, from the disk or online. Returns whether another screen shows now.
static bool open_chapter(const Book *book, int index)
{
    if (index < 0 || index >= book->chapter_count)
        return false;
    if (remove_is_going(book->title, book->chapters[index].name))
        return false;
    if (!book->chapters[index].path && !book_can_read(book, index)) {
        char text[160];
        snprintf(text, sizeof text, "Chapters cannot be read from %.100s",
                 book->stored.sources[book->chapters[index].offer->source].site);
        ui_say(text, false);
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
    float s = list->scale, h = roundf(42 * s);
    x = roundf(x * s);
    y = roundf(y * s);
    w = roundf(w * s);
    if (v.next < 0) {
        text_draw(list, "You have read everything", x, y + 18 * s, 13 * s, theme.text_dim, w);
        return false;
    }
    const Chapter *chapter = &book->chapters[v.next];
    bool clicked = ui_main_button(list, ICON_PLAY, started ? "Continue" : "Start reading",
                                  (Quad){.x = x, .y = y, .w = w, .h = h});
    if (started)
        text_draw(list, chapter->title, x, y + h + 22 * s, 13 * s, theme.text_normal, w);
    return clicked;
}

// ---------------------------------------------------------------- Glow

// The colors of the cover, as if it shone on the background. So small that it takes no time
// to make, because whoever draws it makes it larger and smooth.
enum { LIGHT_W = 96, LIGHT_H = 64 };
static struct {
    Image image;
    uint32_t colors[GLOW_W * GLOW_H], background; // that it is made of
} light;

static float smooth(float x)
{
    return x * x * (3 - 2 * x);
}

// One of the three parts of the color at this place, from 0 to 1 in both directions.
static float light_at(const uint32_t *colors, float x, float y, int shift)
{
    x *= GLOW_W - 1;
    y *= GLOW_H - 1;
    int left = (int)fminf(x, GLOW_W - 2), top = (int)fminf(y, GLOW_H - 2);
    float right = smooth(x - (float)left), down = smooth(y - (float)top), sum = 0;
    for (int i = 0; i < 4; i++) {
        uint32_t color = colors[(top + i / 2) * GLOW_W + left + i % 2];
        sum += (float)(color >> shift & 255) * (i % 2 ? right : 1 - right) * (i / 2 ? down : 1 - down);
    }
    return sum;
}

static void make_light(const uint32_t *colors)
{
    float middle[3] = {0}; // small things of another color must not become stains
    for (int i = 0; i < GLOW_W * GLOW_H * 3; i++)
        middle[i % 3] += (float)(colors[i / 3] >> (16 - 8 * (i % 3)) & 255) / (GLOW_W * GLOW_H);
    image_free(&light.image);
    light.image = (Image){0};
    memcpy(light.colors, colors, sizeof light.colors);
    light.background = theme.background;
    uint32_t *pixels = malloc(LIGHT_W * LIGHT_H * sizeof *pixels);
    if (!pixels)
        return;
    bool bright = theme_is_light();
    for (int i = 0; i < LIGHT_W * LIGHT_H; i++) {
        float x = (float)(i % LIGHT_W) / (LIGHT_W - 1), y = (float)(i / LIGHT_W) / (LIGHT_H - 1);
        float part[3], gray = 0;
        for (int k = 0; k < 3; k++)
            gray += (part[k] = 0.4f * light_at(colors, x, y, 16 - 8 * k) + 0.6f * middle[k]) / 3;
        // Text has to stay readable on top of it, whatever the cover looks like.
        float limited = bright ? fmaxf(gray, 150) : fminf(gray, 120);
        float strength = (bright ? 0.4f : 0.5f) * smooth(1 - y);
        uint32_t color = 0;
        for (int k = 0; k < 3; k++) {
            float c = fmaxf(0, fminf(limited + (part[k] - gray) * 1.3f, 255));
            float below = (float)(theme.background >> (16 - 8 * k) & 255);
            color = color << 8 | (uint32_t)(below + (c - below) * strength + 0.5f);
        }
        pixels[i] = color;
    }
    light.image = (Image){.width = LIGHT_W, .height = LIGHT_H, .pixels = pixels};
}

void detail_view_pictures_lost(void)
{
    if (!light.image.texture)
        return;
    image_free(&light.image);
    memset(light.colors, 0, sizeof light.colors); // so that it is made again
}

static void draw_light(DrawList *list, const char *title, float up)
{
    const Manga *manga = library_find(title);
    uint32_t any = 0;
    for (int i = 0; manga && i < GLOW_W * GLOW_H; i++)
        any |= manga->glow[i];
    if (!any || v.fade <= 0)
        return;
    if (memcmp(light.colors, manga->glow, sizeof light.colors) != 0 ||
        light.background != theme.background)
        make_light(manga->glow);
    if (light.image.width)
        // Also below the sidebar, which may be made of glass.
        draw_quad(list, (Quad){.x = -300 * list->scale, .y = -up,
                               .w = (float)list->width + 600 * list->scale,
                               .h = roundf(GLOW * list->scale),
                               .color = ui_opacity(0, v.fade), .kind = QUAD_IMAGE,
                               .image = &light.image});
}

// A button in a row that is just an icon.
static bool draw_icon_button(DrawList *list, Icon icon, float x, float y, float w, float h)
{
    float s = list->scale, size = roundf(16 * s);
    bool hover = ui_hover(x, y, w, h);
    if (hover)
        draw_quad(list, (Quad){.x = x, .y = y + 6 * s, .w = w, .h = h - 12 * s,
                               .radius = theme_radius(6 * s), .color = theme.card_hover});
    icon_draw(list, icon, x + roundf((w - size) / 2), y + roundf((h - size) / 2), size,
              hover ? theme.text : theme.text_dim);
    return ui_clicked(x, y, w, h);
}

// The right end of a row: how far the user is, or while the pointer is there, a button to
// change it. Right of that, one to download the chapter, or if it is here, to delete it. Returns
// the width of it all.
static float draw_state(DrawList *list, const Book *book, int index, DownloadInfo info,
                        float right, float y, float h, bool row_hover, bool roomy)
{
    const Chapter *chapter = &book->chapters[index];
    const Progress *progress = &chapter->progress;
    float s = list->scale, size = 13 * s;
    char text[48] = "";
    uint32_t color = theme.text_dim;
    Icon icon = ICON_NONE;
    float part = 0; // of the pages
    bool loading = info.state == DOWNLOAD_WAITING || info.state == DOWNLOAD_RUNNING;
    bool failed = info.state == DOWNLOAD_FAILED;
    bool going = remove_is_going(book->title, chapter->name);
    if (going) {
        snprintf(text, sizeof text, "Deleting");
    } else if (failed) {
        snprintf(text, sizeof text, "Download failed");
        color = theme.error;
    } else if (info.total > 0) {
        snprintf(text, sizeof text, "Page %d of %d", info.done, info.total);
        part = (float)info.done / (float)info.total;
        color = theme.accent;
    } else if (loading) {
        snprintf(text, sizeof text, info.state == DOWNLOAD_RUNNING ? "Starting" : "Waiting");
        color = theme.accent;
    } else if ((progress->page > 0 || progress->place > 0) && chapter->pages > 0) {
        snprintf(text, sizeof text, "Page %d of %d", progress->page + 1, chapter->pages);
        part = (float)(progress->page + 1) / (float)chapter->pages;
        color = theme.accent;
    } else if (progress->read) {
        snprintf(text, sizeof text, "Read");
        icon = ICON_CHECK;
    } else if (chapter->path && chapter->pages >= 0) {
        snprintf(text, sizeof text, chapter->pages == 1 ? "%d page" : "%d pages", chapter->pages);
    }
    float beside = 0;
    if (roomy || !chapter->path) { // so that the texts of all rows end at the same place
        beside = roundf(ICON_WIDTH * s);
        right -= beside;
    }
    if (beside > 0 && !going && !loading && !chapter->path) {
        if (draw_icon_button(list, ICON_DOWNLOAD, right, y, beside, h)) {
            download(book, index);
            ui.clicked = false; // or it would open the chapter
            plat_request_redraw();
        }
    } else if (beside > 0 && !going && row_hover && chapter->path) {
        if (draw_icon_button(list, ICON_DELETE, right, y, beside, h))
            open_chapter_menu(book, MENU_DELETE_CHAPTER, index, right, y + 6 * s, beside, h - 12 * s);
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
        return w + beside;
    }
    float w = text_width(text, size), x = right - 12 * s - w, icon_size = roundf(15 * s);
    text_draw(list, text, x, ui_baseline(y, h - (part > 0 ? 7 * s : 0), size), size, color, 0);
    if (part > 0) {
        Quad bar = {.x = roundf(x), .y = roundf(y + h / 2 + 8 * s), .w = roundf(w), .h = roundf(3 * s),
                    .radius = 1.5f * s, .color = ui_card(true)};
        draw_quad(list, bar);
        bar.w = roundf(fmaxf(bar.w * fminf(part, 1), bar.h));
        bar.color = theme.accent;
        draw_quad(list, bar);
    }
    if (!icon)
        return w + 12 * s + beside;
    icon_draw(list, icon, x - icon_size - 6 * s, y + (h - icon_size) / 2, icon_size, color);
    return w + icon_size + 18 * s + beside;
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
    float s = list->scale, h = roundf(26 * s), gap = roundf(6 * s), size = 12 * s;
    float x = left, bottom = 0, more = text_width("+99", size) + 22 * s;
    int row = 0;
    for (int i = 0; i < book->stored.tag_count; i++) {
        const char *tag = book->stored.tags[i];
        bool is_rest = false;
        char rest[16];
        float w = roundf(fminf(text_width(tag, size) + 22 * s, room));
        bool last = i == book->stored.tag_count - 1;
        if (x > left && x + w + (row && !last && !v.all_tags ? gap + more : 0) > left + room) {
            if (row && !v.all_tags) {
                is_rest = true;
                snprintf(rest, sizeof rest, "+%d", book->stored.tag_count - i);
                tag = rest;
                w = roundf(text_width(tag, size) + 22 * s);
                i = book->stored.tag_count;
            } else {
                row++;
                x = left;
                y += h + gap;
            }
        }
        bool hover = ui_hover(x, y, w, h);
        draw_quad(list, (Quad){.x = x, .y = y, .w = w, .h = h, .radius = h / 2,
                               .color = ui_card(hover)});
        text_draw(list, tag, x + 11 * s, ui_baseline(y, h, size), size,
                  hover ? theme.text : theme.text_normal, w - 21 * s);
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
    float s = list->scale, size = 14 * s, arrow = roundf(15 * s), arrow_w = arrow + 6 * s;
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
                .color = ui_card(false)};
    v.buttons[MENU_TITLE] = box;
    bool hover = ui_hover(box.x, box.y, box.w, box.h);
    if (hover)
        draw_quad(list, box);
    uint32_t color = hover ? theme.text : theme.text_normal;
    text_draw(list, text, x, y, size, color, w - arrow_w + 1);
    icon_draw(list, ICON_OPEN, x + w - arrow, y - 12 * s, arrow, color);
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
    Icon icon = only_here ? ICON_SEARCH : busy ? ICON_CLOSE : ICON_DOWNLOAD;
    if (text) {
        Quad box = place(&next, ui_button_width(icon, text, s));
        bool clicked = ui_button(list, icon, text, box.x, box.y);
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
    Quad box = v.buttons[MENU_DELETE] = place(&next, ui_button_width(ICON_DELETE, "Delete", s));
    if (ui_button(list, ICON_DELETE, "Delete", box.x, box.y)) {
        v.menu = MENU_DELETE;
        ui_menu_open(box.x, box.y, box.w, box.h);
    }
    return next.y - y + box.h + 2 * roundf(8 * s);
}

// Above the chapters: by what they are sorted, with an arrow for the
// order. A click on that turns it around. In physical pixels.
static void draw_list_title(DrawList *list, const Book *book, float x, float y, float right)
{
    if (!book->listed || book->chapter_count == 0)
        return;
    float s = list->scale, size = 13 * s, baseline = y + 26 * s;
    heading_draw(list, "Chapters", x, baseline, 18 * s, theme.text, 0);
    if (book->chapter_count < 2)
        return;
    const char *text = "Number";
    float w = text_width(text, size), icon = roundf(14 * s), pad = 9 * s;
    Quad box = {.w = w + icon + 4 * s + 2 * pad, .h = roundf(28 * s), .radius = theme_radius(7 * s),
                .color = ui_card(false)};
    box.x = roundf(right - box.w + pad);
    box.y = roundf(baseline - 19 * s);
    bool hover = ui_hover(box.x, box.y, box.w, box.h);
    if (hover)
        draw_quad(list, box);
    uint32_t color = hover ? theme.text : theme.text_normal;
    text_draw(list, text, box.x + pad, ui_baseline(box.y, box.h, size), size, color, 0);
    icon_draw(list, settings_get()->last_first ? ICON_DOWN : ICON_UP, box.x + pad + w + 4 * s,
              box.y + (box.h - icon) / 2, icon, color);
    if (ui_clicked(box.x, box.y, box.w, box.h))
        turn_order();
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
    if (v.menu != MENU_CHAPTER)
        publications_load(); // what there is to have depends on these
    plat_request_redraw(); // what is above has already been drawn
}

static void describe(const Book *book, char *text, size_t size)
{
    text[0] = 0;
    if (!book->listed)
        return;
    int pages = 0, read = 0, here = 0;
    for (int i = 0; i < book->chapter_count; i++) {
        read += book->chapters[i].progress.read;
        if (!book->chapters[i].path)
            continue;
        here++;
        if (book->chapters[i].pages < 0)
            pages = -1;
        if (pages >= 0)
            pages += book->chapters[i].pages;
    }
    const StoredPublication *publication = publications_find(book->title);
    const char *state = publication ? publication_name(publication->state) : "";
    bool all = publication && publication->all_here && here == book->chapter_count && here > 1;
    int used = snprintf(text, size, "%s%s%s%d chapter%s", state, state[0] ? "  \xC2\xB7  " : "",
                        all ? "All " : "", book->chapter_count,
                        book->chapter_count == 1 ? "" : "s");
    if (here < book->chapter_count)
        used += snprintf(text + used, size - (size_t)used, "  \xC2\xB7  %d downloaded", here);
    if (pages > 0)
        used += snprintf(text + used, size - (size_t)used,
                         pages == 1 ? "  \xC2\xB7  %d page" : "  \xC2\xB7  %d pages", pages);
    if (read > 0)
        snprintf(text + used, size - (size_t)used, "  \xC2\xB7  %d read", read);
}

static void draw(DrawList *list, float dt)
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
    draw_light(list, book->title, still);
    if (ui_back(list, app_manga_is_from(), MARGIN * s, BACK_TOP * s - still, 260 * s)) { // tags can be long
        app_leave_manga();
        return;
    }

    Quad frame = {.x = roundf(MARGIN * s), .y = roundf(TOP * s) - still, .w = roundf(cover_w * s),
                  .h = roundf(cover_h * s), .radius = theme_radius(12 * s)};
    ui_shadow(list, frame, 28, 1);
    ui_cover(list, (Quad){.x = roundf(MARGIN * s), .y = roundf(TOP * s) - still,
                          .w = roundf(cover_w * s), .h = roundf(cover_h * s), .radius = frame.radius, .color = theme.card},
             cover, v.fade, name);

    float names = has_other_names(book, name) ? OTHER_NAMES : 0;
    // Below the cover, or in a narrow window, next to it.
    bool go = wide ? draw_continue(list, book, MARGIN, TOP + cover_h + 20, cover_w)
                   : draw_continue(list, book, text_left, TOP + 74 + names - offset / s,
                                   fminf(width - text_left - MARGIN, 220));
    if (go && open_chapter(book, v.next))
        return;

    char about[128];
    describe(book, about, sizeof about);
    float room = (width - text_left - MARGIN) * s, x = roundf(text_left * s);
    heading_draw(list, name, x, (TOP + 28) * s - offset, (wide ? 34 : 26) * s, theme.text, room);
    if (names > 0)
        draw_other_names(list, book, name, x, (TOP + 54) * s - offset, room);
    text_draw(list, about, x, (TOP + 56 + names) * s - offset, 14 * s, theme.text_normal, room);

    float head_x = roundf(list_left * s), head_w = list_width * s;
    float head = roundf((wide ? TOP + 74 + names : TOP + cover_h + 24) * s);
    const char *tag = NULL;
    head += draw_tags(list, book, head_x, head - offset, head_w, &tag);
    if (tag) {
        app_show_tag(tag);
        return;
    }
    head += draw_buttons(list, book, head_x, head - offset, head_w);
    draw_list_title(list, book, head_x, head + 4 * s - offset, head_x + head_w);
    list_top = head / s + LIST_TITLE;
    if (list_top != v.list_top)
        plat_request_redraw(); // to scroll by the right amount
    v.list_top = list_top;

    if (book->listed && v.count == 0) {
        char nothing[120] = "There is nothing to read in this folder yet";
        if (book->stored.source_count)
            snprintf(nothing, sizeof nothing, "There is nothing to read in %.40s%s",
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
                                   .radius = theme_radius(9 * s), .color = ui_card(false)});
        if (selected)
            draw_quad(list, (Quad){.x = left, .y = y + 11 * s, .w = 3 * s, .h = row - 22 * s,
                                   .radius = 1.5f * s, .color = theme.accent});
        if (k && !hover && !selected)
            ui_line(list, left + 12 * s, y, row_w - 24 * s);
        // A finger must not hit buttons that were not there before it.
        bool buttons = hover && (!ui.tapped || i + 1 == pointed);
        if (buttons)
            v.pointed = i + 1;
        DownloadInfo info = chapter->path ? (DownloadInfo){0}
                                          : download_info(book->title, chapter->name);
        float state_w = draw_state(list, book, i, info, left + row_w, y, row, buttons, roomy);
        float offer_w, state_room = fmaxf(state_w, (STATE + ICON_WIDTH) * s);
        // In a narrow window, the name of the chapter matters more than who it is from.
        float name_w = fminf(text_width(chapter->title, 15 * s), row_w * 0.3f);
        float offer_room = fminf(fminf(row_w * 0.3f, 240 * s),
                                 row_w - state_room - name_w - 62 * s);
        draw_offer(list, book, i, left + row_w - state_room, y, row,
                   fmaxf(offer_room, 40 * s), hover, &offer_w);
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
        uint32_t color = hover || selected        ? theme.text
                         : chapter->progress.read ? theme.text_dim : theme.text_normal;
        char failed[300];
        const char *title = chapter->title;
        if (info.error) {
            snprintf(failed, sizeof failed, "%.150s - %s", title, info.error);
            title = failed;
        }
        text_draw(list, title, left + 12 * s, ui_baseline(y, row, 15 * s), 15 * s, color,
                  row_w - 36 * s - state_w);
    }
    ui_scroll_bar(list, &v.scroll, limit);
    draw_menu(list, book);
}

void detail_view_draw(DrawList *list, float dt)
{
    ui.on_light = true;
    draw(list, dt);
    ui.on_light = false;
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
    case KEY_D: {
        const Book *book = book_update();
        if (v.selected >= 0 && v.selected < book->chapter_count &&
            !remove_is_going(book->title, book->chapters[v.selected].name))
            download(book, v.selected);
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
