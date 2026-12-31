#include "library_view.h"
#include "app.h"
#include "language.h"
#include "library.h"
#include "news.h"
#include "remove.h"
#include "settings.h"
#include "settings_view.h"
#include "tags.h"
#include "text.h"
#include "ui.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

// Logical units.
#define MARGIN 28.0f
#define HEADER 84.0f
#define TAG_HEADER 122.0f // with the way back above it
#define CAPTION 46.0f

typedef struct {
    Scroll scroll;
    bool has_tag;       // shows only the manga with this one:
    char tag[256];
    int selected;       // the place in the grid, -1: none
    char selected_title[1024]; // of its folder, to find it again when the list has changed
    bool show_selected; // scroll until the selected card is visible
    bool drawn;         // at least one frame
    bool ask_delete;    // for the selected manga, once it is in view
    char deleting[1024]; // the manga that the menu is about, "": it is about languages

    // From the last frame, for events.
    float height;
    int count, columns;
    float row;
    Quad language; // the button

    // The positions in the library of those with the tag. Only good until the next update.
    const int *only;
} Grid;

static Grid whole = {.selected = -1, .columns = 1};
static Grid tagged = {.has_tag = true, .selected = -1, .columns = 1};
static Grid *v = &whole; // the one that is on screen

void library_view_reset(void)
{
    whole.scroll = (Scroll){0};
    whole.selected = -1;
    whole.drawn = false;
}

void library_view_set_tag(const char *tag)
{
    snprintf(tagged.tag, sizeof tagged.tag, "%s", tag);
    tagged.scroll = (Scroll){0};
    tagged.selected = -1;
    tagged.drawn = tagged.ask_delete = tagged.show_selected = false;
}

const char *library_view_tag(void)
{
    return tagged.tag;
}

// Call this before looking at the manga in the grid.
static Library *update(void)
{
    Library *library = library_update();
    v->only = NULL;
    v->count = library->count;
    if (v->has_tag) {
        tags_update();
        const Tag *tag = tags_find(v->tag);
        v->only = tag ? tag->manga : NULL;
        v->count = tag ? tag->count : 0;
    }
    return library;
}

static Manga *manga_at(const Library *library, int place)
{
    return &library->manga[v->only ? v->only[place] : place];
}

static void select_manga(const Library *library, int place) // -1: none
{
    v->selected = place < v->count ? place : -1;
    snprintf(v->selected_title, sizeof v->selected_title, "%s",
             v->selected >= 0 ? manga_at(library, v->selected)->title : "");
}

// It may have moved, if there are others now or the user has given it another title.
static void find_selected(const Library *library)
{
    if (v->selected < 0 || (v->selected < v->count &&
                            strcmp(manga_at(library, v->selected)->title, v->selected_title) == 0))
        return;
    int place = 0;
    while (place < v->count && strcmp(manga_at(library, place)->title, v->selected_title) != 0)
        place++;
    bool found = place < v->count;
    v->show_selected = v->show_selected || found;
    select_manga(library, found ? place : v->selected);
}

static void open_language_menu(void)
{
    v->deleting[0] = 0;
    ui_menu_open(v->language.x, v->language.y, v->language.w, v->language.h);
}

// In the top right corner: the language to read in, for every manga that has none of its
// own, and left of it a way to add one. Returns their width.
static float draw_buttons(DrawList *list, float right, float offset)
{
    float s = list->scale, gap = roundf(8 * s);
    const char *name = language_name(settings_get()->language);
    float w = ui_menu_button_width("Language", name, s);
    v->language = (Quad){.x = roundf(right - w), .y = roundf(26 * s) - offset, .w = w,
                        .h = roundf(MENU_BUTTON * s)};
    if (ui_menu_button(list, "Language", name, v->language.x, v->language.y))
        open_language_menu();
    const char *add = "Add from copied link";
    float add_x = v->language.x - gap - ui_button_width(add, s);
    if (add_x < 200 * s)
        return right - v->language.x; // Ctrl+V does the same
    if (ui_button(list, add, add_x, v->language.y))
        app_paste(false);
    return right - add_x;
}

static void draw_menu(DrawList *list)
{
    if (ui_menu_is_open() && v->deleting[0]) {
        if (!library_find(v->deleting))
            ui_menu_close();
        else if (ui_delete_menu(list, "this manga"))
            app_remove(v->deleting, NULL);
        return;
    }
    settings_language_menu(list);
}

static void draw_message(DrawList *list, const Library *library)
{
    float s = list->scale, y = (float)list->height / 2;
    char where[1200];
    if (library->state == LIBRARY_SCANNING)
        return; // almost always over before anyone could read a message
    ui_centered(list, library->state == LIBRARY_MISSING ? "No library folder yet"
                                                        : "Your library is empty",
                y - 22 * s, 22 * s, theme.text);
    snprintf(where, sizeof where, "Put each manga in its own folder inside %s", library->path);
    ui_centered(list, where, y + 10 * s, 14 * s, theme.text_normal);
    ui_centered(list, "Then press F5", y + 34 * s, 14 * s, theme.text_dim);
    ui_centered(list, "Or press F to search MangaDex", y + 72 * s, 14 * s, theme.text_normal);
    ui_centered(list, "Or press S to choose another folder", y + 96 * s, 14 * s, theme.text_normal);
}

// With a tag, above its name. Returns whether it was clicked.
static bool draw_way_back(DrawList *list, float offset)
{
    float s = list->scale, x = (MARGIN - 10) * s, y = 22 * s - offset, h = 34 * s;
    const char *text = "\xE2\x86\x90  Tags";
    float w = text_width(text, 14 * s) + 20 * s;
    bool hover = ui_hover(x, y, w, h);
    if (hover)
        draw_quad(list, (Quad){.x = x, .y = y, .w = w, .h = h, .radius = theme_radius(8 * s), .color = theme.card});
    text_draw(list, text, x + 10 * s, ui_baseline(y, h, 14 * s), 14 * s,
              hover ? theme.text : theme.text_normal, 0);
    return ui_clicked(x, y, w, h);
}

static void draw_card(DrawList *list, Manga *manga, int index, float x, float y, float w, float h,
                      bool going, float dt)
{
    float s = list->scale;
    bool hover = !going && ui_hover(x, y, w, h);
    bool selected = index == v->selected;
    manga->grow = ui_approach(manga->grow, hover, 18, dt, 0.01f);
    if (manga->cover.width)
        manga->fade = v->drawn ? ui_approach(manga->fade, 1, 10, dt, 0.01f) : 1;

    float g = roundf(manga->grow * 4 * s);
    Quad card = {.x = x - g, .y = y - g, .w = w + 2 * g, .h = h + 2 * g, .radius = theme_radius(8 * s),
                 .color = theme.card};
    if (selected) {
        float ring = roundf(3 * s);
        draw_quad(list, (Quad){.x = card.x - ring, .y = card.y - ring, .w = card.w + 2 * ring,
                               .h = card.h + 2 * ring, .radius = card.radius + ring,
                               .color = theme.accent});
    }
    ui_cover(list, card, &manga->cover, manga->fade,
             manga->known ? manga_name(manga) : NULL);

    text_draw(list, manga_name(manga), x, y + h + 22 * s, 14 * s,
              hover || selected ? theme.text : theme.text_normal, w);
    if (going) {
        text_draw(list, "Deleting", x, y + h + 39 * s, 12 * s, theme.text_dim, w);
    } else if (manga->known) {
        char chapters[32];
        snprintf(chapters, sizeof chapters, manga->chapters == 1 ? "%d chapter" : "%d chapters",
                 manga->chapters);
        text_draw(list, chapters, x, y + h + 39 * s, 12 * s, theme.text_dim, w);
        int news = news_count(manga->title);
        float before = text_width(chapters, 12 * s) + 8 * s;
        if (news && before < w) {
            snprintf(chapters, sizeof chapters, "%d new", news);
            text_draw(list, chapters, x + before, y + h + 39 * s, 12 * s, theme.accent, w - before);
        }
    }
}

static void draw(DrawList *list, float dt)
{
    list->background = theme.background;
    Library *library = update();
    if (v->count == 0) {
        if (v->has_tag && draw_way_back(list, 0)) {
            app_show_tags();
            return;
        }
        if (!v->has_tag) {
            draw_message(list, library);
            draw_buttons(list, (float)list->width - MARGIN * list->scale, 0);
        } else if (tags_ready() && library->state != LIBRARY_SCANNING) {
            ui_centered(list, "Nothing in your library has this tag",
                        (float)list->height / 2, 22 * list->scale, theme.text);
        }
        draw_menu(list);
        v->scroll = (Scroll){0};
        v->drawn = true;
        return;
    }

    float s = list->scale, width = (float)list->width / s;
    v->height = (float)list->height / s;
    float header = v->has_tag ? TAG_HEADER : HEADER;
    find_selected(library);

    int columns = (int)((width - 2 * MARGIN + theme.cover_gap) / (theme.cover_size + theme.cover_gap));
    v->columns = columns < 1 ? 1 : columns;
    float card_w = (width - 2 * MARGIN - theme.cover_gap * (float)(v->columns - 1)) / (float)v->columns;
    card_w = floorf(fmaxf(card_w, 40) * s) / s; // whole pixels
    float card_h = roundf(card_w * 1.5f * s) / s;
    v->row = card_h + CAPTION + theme.cover_gap;
    int rows = (v->count + v->columns - 1) / v->columns;

    if (v->show_selected && v->selected >= 0) {
        float top = header + (float)(v->selected / v->columns) * v->row;
        v->scroll.target = fminf(v->scroll.target, v->selected < v->columns ? 0 : top - theme.cover_gap);
        v->scroll.target = fmaxf(v->scroll.target, top + v->row - v->height);
    }
    v->show_selected = false;
    float limit = fmaxf(header + (float)rows * v->row + MARGIN - theme.cover_gap - v->height, 0);
    ui_scroll(&v->scroll, limit, dt);

    // Everything moves by the same whole number of pixels, so that text stays
    // sharp and nothing wobbles.
    float offset = roundf(v->scroll.position * s);
    float top = roundf(header * s), step = roundf(v->row * s);
    float w = roundf(card_w * s), h = roundf(card_h * s), step_x = w + roundf(theme.cover_gap * s);
    float left = roundf(((float)list->width - step_x * (float)v->columns + roundf(theme.cover_gap * s)) / 2);

    char count[48];
    snprintf(count, sizeof count, "%d manga", v->count);
    const char *title = v->has_tag ? v->tag : "Library";
    float right = left + step_x * (float)v->columns - roundf(theme.cover_gap * s);
    float title_w = text_width(title, 28 * s), title_y = (header - 32) * s - offset;
    if (v->has_tag) {
        if (draw_way_back(list, offset)) {
            app_show_tags();
            return;
        }
        title_w = fminf(title_w, right - left);
    } else {
        right -= draw_buttons(list, right, offset);
    }
    float count_x = left + title_w + 14 * s;
    if (left + title_w <= right)
        text_draw(list, title, left, title_y, 28 * s, theme.text, title_w + 1);
    if (count_x + text_width(count, 14 * s) < right)
        text_draw(list, count, count_x, title_y, 14 * s, theme.text_dim, 0);

    int first_row = (int)floorf((offset - top) / step);
    int last_row = (int)ceilf((offset - top + (float)list->height) / step);
    first_row = first_row < 0 ? 0 : first_row;
    last_row = last_row > rows ? rows : last_row;
    if (ui.clicked && !ui_menu_is_open())
        v->selected = -1; // unless there is something under the pointer
    for (int i = first_row * v->columns; i < last_row * v->columns && i < v->count; i++) {
        float x = left + (float)(i % v->columns) * step_x;
        float y = top + (float)(i / v->columns) * step - offset;
        Manga *manga = manga_at(library, i);
        bool going = remove_is_going(manga->title, NULL);
        if (i == v->selected && v->ask_delete && v->scroll.position == v->scroll.target) {
            v->ask_delete = false;
            snprintf(v->deleting, sizeof v->deleting, "%s", manga->title);
            if (!going)
                ui_menu_open(x, roundf(y + h / 2), w, 0); // there may be no room below
        }
        if (!going && ui_clicked(x, y, w, h)) {
            select_manga(library, i);
            app_show_manga(manga->title);
            return;
        }
        draw_card(list, manga, i, x, y, w, h, going, dt);
    }
    ui_scroll_bar(list, &v->scroll, limit);
    draw_menu(list);

    // Load what is visible, then one screen ahead; keep two screens around.
    int screen = (last_row - first_row + 1) * v->columns;
    int first = first_row * v->columns, last = last_row * v->columns;
    int ahead = last + screen > v->count ? v->count : last + screen;
    library_want(v->only, first, ahead, first - 2 * screen < 0 ? 0 : first - 2 * screen,
                 last + 2 * screen > v->count ? v->count : last + 2 * screen);

    v->drawn = true;
}

static void select_card(int index)
{
    const Library *library = update();
    if (v->count == 0)
        return;
    select_manga(library, index < 0 ? 0 : index >= v->count ? v->count - 1 : index);
    v->show_selected = true;
}

static void on_key(Key key)
{
    // The first arrow key selects something that is on screen.
    if (key >= KEY_LEFT && key <= KEY_DOWN && v->selected < 0) {
        int row = (int)ceilf((v->scroll.position - (v->has_tag ? TAG_HEADER : HEADER)) / fmaxf(v->row, 1));
        select_card((row < 0 ? 0 : row) * v->columns);
        return;
    }
    switch (key) {
    case KEY_LEFT:
        select_card(v->selected - 1);
        break;
    case KEY_RIGHT:
        select_card(v->selected + 1);
        break;
    case KEY_UP:
        if (v->selected >= v->columns)
            select_card(v->selected - v->columns);
        break;
    case KEY_DOWN:
        if (v->selected / v->columns < (v->count - 1) / v->columns)
            select_card(v->selected + v->columns);
        break;
    case KEY_PAGE_UP:
        v->scroll.target -= v->height * 0.85f;
        break;
    case KEY_PAGE_DOWN:
        v->scroll.target += v->height * 0.85f;
        break;
    case KEY_HOME:
        v->scroll.target = 0;
        break;
    case KEY_END:
        v->scroll.target = (float)(v->count / v->columns + 2) * v->row; // cut down when drawing
        break;
    case KEY_ENTER: {
        const Library *library = update();
        if (v->selected >= 0 && v->selected < v->count &&
            !remove_is_going(manga_at(library, v->selected)->title, NULL))
            app_show_manga(manga_at(library, v->selected)->title);
        break;
    }
    case KEY_DELETE:
        v->ask_delete = v->show_selected = v->selected >= 0 && v->selected < v->count;
        break;
    case KEY_BACK:
        v->selected = -1;
        if (v->has_tag)
            app_show_tags();
        break;
    case KEY_T:
        app_show_tags();
        break;
    case KEY_F:
        app_show_search(NULL, false);
        break;
    case KEY_S:
        app_show_settings();
        break;
    case KEY_L:
        if (!v->has_tag && v->scroll.position < HEADER)
            open_language_menu();
        break;
    case KEY_F5:
        v->selected = -1;
        library_rescan();
        app_check();
        break;
    default:
        break;
    }
}

static void on_event(const Event *event)
{
    ui_scroll_event(&v->scroll, event);
    if (event->type == EVENT_KEY)
        on_key(event->key);
}

void library_view_draw(DrawList *list, float dt)
{
    v = &whole;
    draw(list, dt);
}

void library_view_event(const Event *event)
{
    v = &whole;
    on_event(event);
}

void library_view_draw_tag(DrawList *list, float dt)
{
    v = &tagged;
    draw(list, dt);
}

void library_view_tag_event(const Event *event)
{
    v = &tagged;
    on_event(event);
}
