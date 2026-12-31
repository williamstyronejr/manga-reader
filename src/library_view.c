#include "library_view.h"
#include "app.h"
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
#define GAP 20.0f
#define MIN_CARD 150.0f
#define HEADER 84.0f
#define CAPTION 46.0f

static struct {
    Scroll scroll;
    int selected;       // -1: none
    char selected_title[1024]; // of its folder, to find it again when the list has changed
    int serial;         // of the list that `selected` is a position in
    bool show_selected; // scroll until the selected card is visible
    bool drawn;         // at least one frame
    bool ask_delete;    // for the selected manga, once it is in view
    char deleting[1024]; // the manga that the menu is about, "": it is about languages

    // From the last frame, for events.
    float height;
    int count, columns;
    float row;
    Quad language; // the button
} v = {.selected = -1, .columns = 1};

void library_view_reset(void)
{
    v.scroll = (Scroll){0};
    v.selected = -1;
    v.drawn = false;
}

static void select_manga(const Library *library, int index) // -1: none
{
    v.selected = index < library->count ? index : -1;
    v.serial = library->serial;
    snprintf(v.selected_title, sizeof v.selected_title, "%s",
             v.selected >= 0 ? library->manga[v.selected].title : "");
}

// It may have moved, if there are others now or the user has given it another title.
static void find_selected(const Library *library)
{
    if (v.selected < 0 || v.serial == library->serial)
        return;
    const Manga *manga = library_find(v.selected_title);
    int index = manga ? (int)(manga - library->manga) : v.selected;
    v.show_selected = v.show_selected || (manga && index != v.selected);
    select_manga(library, index);
}

static void open_language_menu(void)
{
    v.deleting[0] = 0;
    ui_menu_open(v.language.x, v.language.y, v.language.w, v.language.h);
}

// In the top right corner, up to right: the settings, the language to read in, for every
// manga that has none of its own, and ways to find one. Returns their width.
static float draw_buttons(DrawList *list, float right, float offset)
{
    float s = list->scale, gap = roundf(8 * s), x = right;
    const char *name = language_name(settings_get()->language);
    float w = ui_menu_button_width("Language", name, s);
    float settings_w = ui_button_width("Settings", s);
    if (right - settings_w - gap - w >= MARGIN * s) { // S does the same
        if (ui_button(list, "Settings", roundf(right - settings_w), roundf(26 * s) - offset))
            app_show_settings();
        x = roundf(right - settings_w) - gap;
    }
    v.language = (Quad){.x = roundf(x - w), .y = roundf(26 * s) - offset, .w = w,
                        .h = roundf(MENU_BUTTON * s)};
    if (ui_menu_button(list, "Language", name, v.language.x, v.language.y))
        open_language_menu();
    float left = v.language.x - gap - ui_button_width("Search", s);
    if (left < MARGIN * s)
        return right - v.language.x; // F does the same
    if (ui_button(list, "Search", left, v.language.y))
        app_show_search(NULL, false);
    const char *add = "Add from copied link";
    float add_x = left - gap - ui_button_width(add, s);
    if (add_x < 200 * s)
        return right - left; // Ctrl+V does the same
    if (ui_button(list, add, add_x, v.language.y))
        app_paste(false);
    return right - add_x;
}

static void draw_menu(DrawList *list)
{
    if (ui_menu_is_open() && v.deleting[0]) {
        if (!library_find(v.deleting))
            ui_menu_close();
        else if (ui_delete_menu(list, "this manga"))
            app_remove(v.deleting, NULL);
        return;
    }
    MenuItem items[80];
    int count = 0;
    for (; ui_menu_is_open() && count < language_count && count < 80; count++)
        items[count] = (MenuItem){
            .text = languages[count].name,
            .checked = strcmp(languages[count].code, settings_get()->language) == 0};
    int chosen = ui_menu(list, items, count);
    if (chosen < 0)
        return;
    Settings settings = *settings_get();
    snprintf(settings.language, sizeof settings.language, "%s", languages[chosen].code);
    settings_set(settings);
    plat_request_redraw(); // the button has already been drawn
}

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
    ui_centered(list, "Or press F to search MangaDex", y + 72 * s, 14 * s, TEXT_NORMAL);
    ui_centered(list, "Or press S to choose another folder", y + 96 * s, 14 * s, TEXT_NORMAL);
}

static void draw_card(DrawList *list, Manga *manga, int index, float x, float y, float w, float h,
                      bool going, float dt)
{
    float s = list->scale;
    bool hover = !going && ui_hover(x, y, w, h);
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
             manga->known ? manga_name(manga) : NULL);

    text_draw(list, manga_name(manga), x, y + h + 22 * s, 14 * s,
              hover || selected ? TEXT_BRIGHT : TEXT_NORMAL, w);
    if (going) {
        text_draw(list, "Deleting", x, y + h + 39 * s, 12 * s, TEXT_DIM, w);
    } else if (manga->known) {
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
        draw_buttons(list, (float)list->width - MARGIN * list->scale, 0);
        draw_menu(list);
        v.count = 0;
        v.scroll = (Scroll){0};
        v.drawn = true;
        return;
    }

    float s = list->scale, width = (float)list->width / s;
    v.height = (float)list->height / s;
    v.count = library->count;
    find_selected(library);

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
    float count_x = left + text_width("Library", 28 * s) + 14 * s;
    float right = left + step_x * (float)v.columns - roundf(GAP * s);
    right -= draw_buttons(list, right, offset);
    if (left + text_width("Library", 28 * s) < right)
        text_draw(list, "Library", left, 52 * s - offset, 28 * s, TEXT_BRIGHT, 0);
    if (count_x + text_width(count, 14 * s) + 14 * s < right)
        text_draw(list, count, count_x, 52 * s - offset, 14 * s, TEXT_DIM, 0);

    int first_row = (int)floorf((offset - top) / step);
    int last_row = (int)ceilf((offset - top + (float)list->height) / step);
    first_row = first_row < 0 ? 0 : first_row;
    last_row = last_row > rows ? rows : last_row;
    if (ui.clicked && !ui_menu_is_open())
        v.selected = -1; // unless there is something under the pointer
    for (int i = first_row * v.columns; i < last_row * v.columns && i < v.count; i++) {
        float x = left + (float)(i % v.columns) * step_x;
        float y = top + (float)(i / v.columns) * step - offset;
        bool going = remove_is_going(library->manga[i].title, NULL);
        if (i == v.selected && v.ask_delete && v.scroll.position == v.scroll.target) {
            v.ask_delete = false;
            snprintf(v.deleting, sizeof v.deleting, "%s", library->manga[i].title);
            if (!going)
                ui_menu_open(x, roundf(y + h / 2), w, 0); // there may be no room below
        }
        if (!going && ui_clicked(x, y, w, h)) {
            select_manga(library, i);
            app_show_manga(library->manga[i].title);
            return;
        }
        draw_card(list, &library->manga[i], i, x, y, w, h, going, dt);
    }
    ui_scroll_bar(list, &v.scroll, limit);
    draw_menu(list);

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
    select_manga(library_update(), index < 0 ? 0 : index >= v.count ? v.count - 1 : index);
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
        if (v.selected >= 0 && v.selected < v.count &&
            !remove_is_going(library_update()->manga[v.selected].title, NULL))
            app_show_manga(library_update()->manga[v.selected].title);
        break;
    case KEY_DELETE:
        v.ask_delete = v.show_selected = v.selected >= 0 && v.selected < v.count;
        break;
    case KEY_BACK:
        v.selected = -1;
        break;
    case KEY_F:
        app_show_search(NULL, false);
        break;
    case KEY_S:
        app_show_settings();
        break;
    case KEY_L:
        if (v.scroll.position < HEADER)
            open_language_menu();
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
