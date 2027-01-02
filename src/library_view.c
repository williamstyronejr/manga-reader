#include "library_view.h"
#include "app.h"
#include "language.h"
#include "library.h"
#include "news.h"
#include "publications.h"
#include "recent.h"
#include "remove.h"
#include "settings.h"
#include "settings_view.h"
#include "tags.h"
#include "ui.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

// Logical units.
#define HEADER 88.0f
#define TAG_HEADER 122.0f // with the way back above it
#define CAPTION 48.0f

typedef struct {
    Scroll scroll;
    bool has_tag;       // shows only the manga with this one:
    char tag[256];
    int selected;       // the place in the grid, -1: none
    char selected_title[1024]; // of its folder, to find it again when the list has changed
    int selected_recent; // the card in the row above the grid, -1: none. Never both
    bool show_selected; // scroll until the selected card is visible
    bool drawn;         // at least one frame
    bool ask_delete;    // for the selected manga, once it is in view
    char deleting[1024]; // the manga that the menu is about, "": it is about languages

    // From the last frame, for events.
    float height;
    int count, columns;
    int recent;   // the cards in the row above the grid; 0: there is no row
    float header; // all that is above the grid
    float row;
    Quad language; // the button

    // The positions in the library of those with the tag. Only good until the next update.
    const int *only;
} Grid;

static Grid whole = {.selected = -1, .selected_recent = -1, .columns = 1};
static Grid tagged = {.has_tag = true, .selected = -1, .selected_recent = -1, .columns = 1};
static Grid *v = &whole; // the one that is on screen

void library_view_reset(void)
{
    whole.scroll = (Scroll){0};
    whole.selected = whole.selected_recent = -1;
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

// Finds out how much there is above the grid. The row comes and goes, and a grid that the user
// has scrolled down should not move then.
static void measure_header(const Library *library, float width)
{
    float before = v->header;
    v->recent = v->has_tag ? 0 : recent_update(library, width - 2 * MARGIN);
    v->header = (v->has_tag ? TAG_HEADER : HEADER) + (v->recent ? RECENT_HEIGHT : 0);
    if (v->drawn && v->scroll.position > before) {
        v->scroll.position += v->header - before;
        v->scroll.target += v->header - before;
    }
    if (v->selected_recent >= v->recent)
        v->selected_recent = v->recent - 1;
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
    v->language = (Quad){.x = roundf(right - w), .y = roundf(28 * s) - offset, .w = w,
                        .h = roundf(MENU_BUTTON * s)};
    if (ui_menu_button(list, "Language", name, v->language.x, v->language.y))
        open_language_menu();
    const char *add = "Add from copied link";
    float add_x = v->language.x - gap - ui_button_width(ICON_LINK, add, s);
    if (add_x < 200 * s)
        return right - v->language.x; // Ctrl+V does the same
    if (ui_button(list, ICON_LINK, add, add_x, v->language.y))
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
    float icon = roundf(40 * s);
    icon_draw(list, ICON_LIBRARY, ((float)list->width - icon) / 2, y - 96 * s, icon, theme.text_faint);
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
    float s = list->scale;
    return ui_back(list, "Tags", MARGIN * s, BACK_TOP * s - offset, 200 * s);
}

// How many chapters are new, on top of the cover.
static void draw_news(DrawList *list, int count, Quad card)
{
    float s = list->scale, size = 12 * s, edge = roundf(8 * s);
    char text[24];
    snprintf(text, sizeof text, "%d new", count);
    float w = roundf(heading_width(text, size) + 16 * s), h = roundf(22 * s);
    if (!count || w + 2 * edge > card.w)
        return;
    Quad badge = {.x = card.x + card.w - w - edge, .y = card.y + edge, .w = w, .h = h,
                  .radius = h / 2, .color = theme.accent};
    draw_quad(list, badge);
    heading_draw(list, text, badge.x + 8 * s, ui_baseline(badge.y, h, size), size,
                 theme.accent_text, 0);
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
    Quad card = {.x = x - g, .y = y - g, .w = w + 2 * g, .h = h + 2 * g, .radius = theme_radius(10 * s),
                 .color = theme.card};
    if (manga->grow > 0)
        ui_shadow(list, card, 20, manga->grow);
    if (selected)
        ui_ring(list, card);
    ui_cover(list, card, &manga->cover, manga->fade,
             manga->known ? manga_name(manga) : NULL);
    if (!going)
        draw_news(list, news_count(manga->title), card);

    text_draw(list, manga_name(manga), x, y + h + 24 * s, 14 * s, theme.text, w);
    char about[48] = "Deleting";
    const StoredPublication *publication = publications_find(manga->title);
    bool completed = publication && publication->state == PUBLICATION_COMPLETED;
    if (!going && completed && publication->all_here && manga->chapters > 1)
        snprintf(about, sizeof about, "All %d chapters", manga->chapters);
    else if (!going)
        snprintf(about, sizeof about, manga->chapters == 1 ? "%d chapter%s" : "%d chapters%s",
                 manga->chapters, completed ? " \xC2\xB7 Completed" : "");
    if (going || manga->known)
        text_draw(list, about, x, y + h + 42 * s, 12 * s, theme.text_dim, w);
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
    measure_header(library, width);
    float header = v->header;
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
        v->scroll.target = fminf(v->scroll.target, v->selected < v->columns && !v->recent ? 0 : top - theme.cover_gap);
        v->scroll.target = fmaxf(v->scroll.target, top + v->row - v->height);
    } else if (v->show_selected && v->selected_recent >= 0) {
        v->scroll.target = 0;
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
    float title_w = heading_width(title, TITLE_SIZE * s);
    float title_y = (TITLE_LINE + (v->has_tag ? TAG_HEADER - HEADER : 0)) * s - offset;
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
        heading_draw(list, title, left, title_y, TITLE_SIZE * s, theme.text, title_w + 1);
    if (count_x + text_width(count, 14 * s) < right)
        text_draw(list, count, count_x, title_y, 14 * s, theme.text_dim, 0);

    int first_row = (int)floorf((offset - top) / step);
    int last_row = (int)ceilf((offset - top + (float)list->height) / step);
    first_row = first_row < 0 ? 0 : first_row;
    last_row = last_row > rows ? rows : last_row;
    if (ui.clicked && !ui_menu_is_open())
        v->selected = v->selected_recent = -1; // unless there is something under the pointer
    if (v->recent) {
        int card = recent_draw(list, library, left, HEADER * s - offset,
                               v->selected_recent, dt);
        if (card >= 0)
            app_read_on(recent_manga(card));
    }
    bool wait = !v->has_tag && recent_is_unknown(); // covers load in the meantime
    for (int i = first_row * v->columns; !wait && i < last_row * v->columns && i < v->count; i++) {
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
    if (!wait)
        ui_scroll_bar(list, &v->scroll, limit);
    draw_menu(list);

    // Load what is visible, then one screen ahead; keep two screens around.
    int screen = (last_row - first_row + 1) * v->columns;
    int first = first_row * v->columns, last = last_row * v->columns;
    if (v->recent) {
        const int *places;
        int cards = recent_places(&places);
        library_want_also(places, cards);
    }
    int ahead = last + screen > v->count ? v->count : last + screen;
    library_want(v->only, first, ahead, first - 2 * screen < 0 ? 0 : first - 2 * screen,
                 last + 2 * screen > v->count ? v->count : last + 2 * screen);

    v->drawn = !wait;
}

static void select_card(int index)
{
    const Library *library = update();
    if (v->count == 0)
        return;
    select_manga(library, index < 0 ? 0 : index >= v->count ? v->count - 1 : index);
    v->show_selected = true;
}

static void select_recent(int card)
{
    v->selected = -1;
    v->selected_recent = card < 0 ? 0 : card >= v->recent ? v->recent - 1 : card;
    v->show_selected = true;
}

// While a card in the row above the grid is selected. Returns whether that was all.
static bool on_recent_key(Key key)
{
    int card = v->selected_recent;
    if (key == KEY_LEFT || key == KEY_RIGHT) {
        select_recent(card + (key == KEY_RIGHT ? 1 : -1));
    } else if (key == KEY_DOWN) {
        v->selected_recent = -1;
        select_card(0);
    } else if (key == KEY_ENTER) {
        app_read_on(recent_manga(card));
    } else if (key == KEY_BACK) {
        v->selected_recent = -1;
    } else {
        return key == KEY_UP;
    }
    return true;
}

static void on_key(Key key)
{
    if (v->selected_recent >= 0 && on_recent_key(key))
        return;
    // The first arrow key selects something that is on screen.
    if (key >= KEY_LEFT && key <= KEY_DOWN && v->selected < 0) {
        int row = (int)ceilf((v->scroll.position - v->header) / fmaxf(v->row, 1));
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
        else if (v->recent)
            select_recent(v->selected * v->recent / v->columns); // about what is above it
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
