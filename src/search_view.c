#include "search_view.h"
#include "app.h"
#include "book.h"
#include "download.h"
#include "fs.h"
#include "language.h"
#include "library.h"
#include "names.h"
#include "search.h"
#include "settings.h"
#include "text.h"
#include "textbox.h"
#include "ui.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

// Logical units.
#define MARGIN 28.0f
#define COLUMN 820.0f // the widest that everything gets
#define HEADER 124.0f // stays while the rest scrolls
#define LABEL 38.0f
#define MATCH 40.0f   // a row of something in the library
#define ROW 132.0f    // of something on the site; more when it is selected
#define PAD 12.0f
#define COVER 72.0f
#define LINE 18.0f
#define PAUSE_NS 350000000u // without typing before the site is asked

enum { MAX_MATCHES = 8, MAX_LINES = 30 };

static struct {
    TextBox box;
    bool for_open_manga;
    char typed[256];    // as of the last frame
    char searched[256]; // what the site was asked for
    uint64_t ask_at;    // when it is asked for what was typed, or 0
    bool now;           // Enter: do not wait

    int selected; // first those in the library, then those on the site; -1: none
    bool show_selected, enter;
    int serial; // see Search
    Scroll scroll;

    // From the last frame, for events.
    float height;
    int count;
} v = {.selected = -1};

void search_view_open(const char *words, bool for_open_manga)
{
    v.for_open_manga = for_open_manga;
    v.selected = -1;
    v.enter = false;
    if (words) {
        textbox_set(&v.box, words);
        v.searched[0] = 0;
        v.now = true;
    }
    v.box.all = v.box.text[0] != 0; // whoever comes back wants to type something new
}

bool search_view_is_for_open_manga(void)
{
    return v.for_open_manga;
}

// Asks the site once the user has stopped typing.
static void update_search(const Search *search)
{
    if (strcmp(v.typed, v.box.text) != 0) {
        strcpy(v.typed, v.box.text);
        v.selected = -1;
        v.ask_at = plat_now_ns() + PAUSE_NS;
        app_stay();
    }
    bool blank = !v.typed[strspn(v.typed, " ")];
    if (blank && v.searched[0]) {
        v.searched[0] = 0;
        search_for(extractors[0], "", "", false);
    }
    if (v.now || (v.ask_at && plat_now_ns() >= v.ask_at)) {
        // A single letter would find nearly everything.
        bool enough = v.now || strlen(v.typed) > 1;
        bool again = v.now && search->state == SEARCH_FAILED;
        if (!blank && enough && (again || strcmp(v.typed, v.searched) != 0)) {
            strcpy(v.searched, v.typed);
            search_for(extractors[0], v.typed, settings_get()->language,
                       settings_get()->erotica);
        }
        v.ask_at = 0;
        v.now = false;
    }
    if (v.ask_at)
        plat_redraw_at(v.ask_at);
}

static void go_back(void)
{
    if (v.for_open_manga)
        app_show_manga(NULL);
    else
        app_show_library();
}

// Draws the text in lines and returns how many. Without a list it only counts them.
static int draw_lines(DrawList *list, float s, const char *text, float x, float y, float width,
                      int most)
{
    float size = 13 * s;
    int lines = 0;
    while (*text && lines < most) {
        size_t length = text_fit(text, size, width, true);
        length = length ? length : strlen(text); // too narrow for a single letter
        if (list) {
            char line[600];
            bool last = lines == most - 1 && text[length];
            // If there is more, the dots at the end say so.
            snprintf(line, sizeof line, "%.*s", last ? (int)sizeof line - 1 : (int)length, text);
            text_draw(list, line, x, y + (float)lines * LINE * s, size, TEXT_NORMAL,
                      last ? width : 0);
        }
        text += length;
        text += strspn(text, " \n");
        lines++;
    }
    return lines;
}

// Where the text about a result goes, below its top.
static float about_top(const SearchResult *result)
{
    return result->about.other_title[0] && text_is_known(result->about.other_title) ? 88 : 69;
}

static float text_room(float column)
{
    return column - 3 * PAD - COVER - 4;
}

// While it is selected, so that everything has room.
static float open_height(const SearchResult *result, float column, float s)
{
    int lines = draw_lines(NULL, s, result->about.about, 0, 0, text_room(column) * s, MAX_LINES);
    return fmaxf(ROW, about_top(result) + (float)(lines - 1) * LINE + 16);
}

// The manga in the library that is linked to a result, or NULL.
static const Manga *linked_to(const SearchResult *result)
{
    const char *folder = v.for_open_manga ? NULL : names_with_link(result->about.url);
    return folder ? library_find(folder) : NULL;
}

// Whether another one in the library has one of its titles.
static bool may_be_here(const SearchResult *result)
{
    Similar similar = {0};
    for (const char *title = result->about.titles; title && !v.for_open_manga;) {
        names_add_similar(&similar, title, extractors[0]->name);
        title = strchr(title, '\n');
        title = title ? title + 1 : NULL;
    }
    return similar.count > 0;
}

static bool use_result(const SearchResult *result) // true: another screen shows now
{
    const Manga *here = linked_to(result);
    if (here) {
        app_show_manga(here->title);
        return true;
    }
    app_add(result->about.url, v.for_open_manga);
    return v.for_open_manga;
}

static void draw_highlight(DrawList *list, float x, float y, float w, float h, bool selected)
{
    float s = list->scale;
    draw_quad(list, (Quad){.x = x, .y = y + s, .w = w, .h = h - 2 * s, .radius = 8 * s,
                           .color = CARD});
    if (selected)
        draw_quad(list, (Quad){.x = x, .y = y + 11 * s, .w = 3 * s, .h = h - 22 * s,
                               .radius = 1.5f * s, .color = ACCENT});
}

static bool draw_action(DrawList *list, const char *text, float x, float y, float w)
{
    float s = list->scale, h = roundf(28 * s);
    draw_quad(list, (Quad){.x = x, .y = y, .w = w, .h = h, .radius = 8 * s,
                           .color = ui_hover(x, y, w, h) ? 0xFF9AB3FF : ACCENT});
    text_draw(list, text, x + 12 * s, ui_baseline(y, h, 13 * s), 13 * s, 0xFF000000 | BACKGROUND,
              0);
    return ui_clicked(x, y, w, h);
}

// Returns whether it was clicked, not counting the button.
static bool draw_result(DrawList *list, SearchResult *result, bool selected, float x, float y,
                        float w, float h, float dt, bool *use)
{
    const FoundEntry *about = &result->about;
    float s = list->scale, column = w / s;
    bool hover = ui_hover(x, y, w, h);
    if (hover || selected)
        draw_highlight(list, x, y, w, h, selected);
    if (result->cover.width)
        result->fade = ui_approach(result->fade, 1, 10, dt, 0.01f);
    ui_cover(list, (Quad){.x = roundf(x + PAD * s), .y = roundf(y + PAD * s),
                          .w = roundf(COVER * s), .h = roundf(COVER * 1.5f * s), .radius = 6 * s,
                          .color = hover || selected ? 0xFF33333E : CARD},
             &result->cover, result->fade, about->cover ? NULL : about->title);

    bool here = linked_to(result) != NULL;
    const char *state = here ? "In your library" : may_be_here(result) ? "Maybe in your library" : "";
    const char *action = v.for_open_manga ? "Use this one" : here ? "Open" : "Add to library";
    float left = roundf(x + (2 * PAD + COVER + 4) * s), room = text_room(column) * s;
    float button_w;
    *use = false;
    if (app_is_adding(about->url)) {
        button_w = text_width("Adding...", 13 * s);
        text_draw(list, "Adding...", x + w - PAD * s - button_w, y + 27 * s, 13 * s, ACCENT, 0);
    } else {
        button_w = ui_button_width(action, s);
        float button_x = roundf(x + w - PAD * s - button_w), button_y = roundf(y + 8 * s);
        if (hover || selected)
            *use = draw_action(list, action, button_x, button_y, button_w);
        else
            text_draw(list, state, x + w - PAD * s - text_width(state, 13 * s), y + 27 * s, 13 * s,
                      TEXT_DIM, 0);
        button_w = fmaxf(button_w, text_width(state, 13 * s));
    }

    text_draw(list, about->title, left, y + 27 * s, 16 * s, TEXT_BRIGHT,
              fmaxf(room - button_w - 16 * s, 1));
    float top = about_top(result);
    if (top > 80)
        text_draw(list, about->other_title, left, y + 46 * s, 13 * s, TEXT_NORMAL, room);
    char facts[300], year[16] = "";
    if (about->year > 0)
        snprintf(year, sizeof year, "%d", about->year);
    const char *const parts[] = {about->authors, year, about->status};
    facts[0] = 0;
    for (int i = 0; i < 3; i++) {
        size_t used = strlen(facts);
        if (parts[i][0])
            snprintf(facts + used, sizeof facts - used, "%s%.200s", used ? "  \xC2\xB7  " : "",
                     parts[i]);
    }
    float facts_y = y + (top - 22) * s, facts_w = 0;
    if (facts[0]) {
        text_draw(list, facts, left, facts_y, 13 * s, TEXT_DIM, room);
        facts_w = text_width(facts, 13 * s) + 14 * s;
    }
    if (!about->in_language && facts_w < room) {
        snprintf(facts, sizeof facts, "Not in %s", language_name(settings_get()->language));
        text_draw(list, facts, left + facts_w, facts_y, 13 * s, 0xFFE8B98C, room - facts_w);
    }
    int lines = selected ? MAX_LINES : 1 + (int)((ROW - 14 - top) / LINE);
    draw_lines(list, s, about->about, left, y + top * s, room, lines);
    return !*use && ui_clicked(x, y, w, h);
}

// Whether to show erotica, in the top right corner. Returns the width.
static float draw_switch(DrawList *list, float right)
{
    float s = list->scale;
    Settings settings = *settings_get();
    const char *text = settings.erotica ? "Erotica: shown" : "Erotica: hidden";
    float w = ui_button_width(text, s);
    if (ui_button(list, text, roundf(right - w), roundf(24 * s))) {
        settings.erotica = !settings.erotica;
        settings_set(settings);
        v.searched[0] = 0; // the same words find something else now
        v.now = true;
        plat_request_redraw();
    }
    return w;
}

static void draw_header(DrawList *list, float left, float w)
{
    float s = list->scale;
    draw_quad(list, (Quad){.w = (float)list->width, .h = roundf(HEADER * s),
                           .color = 0xFF000000 | BACKGROUND});
    const Book *book = v.for_open_manga ? book_update() : NULL;
    char text[200];
    snprintf(text, sizeof text, "\xE2\x86\x90  %.150s", book && book->title ? library_name(book->title) : "Library");
    float x = left - 10 * s, y = 22 * s, h = 34 * s;
    float room = fmaxf(w - draw_switch(list, left + w) - 30 * s, 1);
    float text_w = fminf(text_width(text, 14 * s), room), back_w = text_w + 20 * s;
    bool hover = ui_hover(x, y, back_w, h);
    if (hover)
        draw_quad(list, (Quad){.x = x, .y = y, .w = back_w, .h = h, .radius = 8 * s,
                               .color = CARD});
    text_draw(list, text, x + 10 * s, ui_baseline(y, h, 14 * s), 14 * s,
              hover ? TEXT_BRIGHT : TEXT_NORMAL, text_w + 1);
    char hint[100];
    snprintf(hint, sizeof hint, v.for_open_manga ? "Search %s" : "Search your library and %s",
             extractors[0]->name);
    textbox_draw(list, &v.box, hint, left, roundf(66 * s), w, roundf(44 * s));
    if (ui_clicked(x, y, back_w, h))
        go_back();
}

static void draw_label(DrawList *list, const char *text, float x, float y, float room)
{
    float s = list->scale;
    text_draw(list, text, x, y + 22 * s, 13 * s, TEXT_DIM, room);
}

void search_view_draw(DrawList *list, float dt)
{
    list->background = BACKGROUND;
    const Library *library = library_update();
    names_update();
    const Search *search = search_update();
    update_search(search);
    if (search->serial != v.serial) { // other results
        v.serial = search->serial;
        v.selected = -1;
        v.scroll.target = 0;
    }

    float s = list->scale, width = (float)list->width / s;
    float column = fmaxf(fminf(width - 2 * MARGIN, COLUMN), 60);
    float left = roundf((width - column) / 2 * s), w = roundf(column * s);
    v.height = (float)list->height / s;

    NameMatch matches[MAX_MATCHES];
    int found = v.for_open_manga ? 0 : names_search(v.typed, matches, MAX_MATCHES);
    int here = found < MAX_MATCHES ? found : MAX_MATCHES;
    v.count = here + search->count;
    if (v.selected >= v.count)
        v.selected = -1;

    // The order from top to bottom, and how high it gets.
    float site_top = HEADER + (here ? LABEL + (float)here * MATCH + (found > here ? 30 : 8) : 0);
    float results_top = site_top + LABEL;
    int open = v.selected - here; // the result that shows everything about itself
    float open_h = open >= 0 ? open_height(&search->results[open], column, s) : ROW;
    float end = results_top + (float)search->count * ROW + (open >= 0 ? open_h - ROW : 0);
    if (v.show_selected && v.selected >= 0) {
        float top = open >= 0 ? results_top + (float)open * ROW
                              : HEADER + LABEL + (float)v.selected * MATCH;
        float h = open >= 0 ? open_h : MATCH;
        v.scroll.target = fmaxf(v.scroll.target, top + h + PAD - v.height);
        v.scroll.target = fminf(v.scroll.target, v.selected ? top - HEADER - PAD : 0);
    }
    v.show_selected = false;
    float limit = fmaxf(end + 60 - v.height, 0);
    ui_scroll(&v.scroll, limit, dt);
    float offset = roundf(v.scroll.position * s);

    // Nothing that is under the header can be pointed at.
    bool pointer = ui.has_pointer;
    ui.has_pointer = pointer && ui.pointer_y >= HEADER * s;
    bool enter = v.enter;
    v.enter = false;
    if (here)
        draw_label(list, "In your library", left, HEADER * s - offset, w);
    for (int i = 0; i < here; i++) {
        const Manga *manga = &library->manga[matches[i].manga];
        float x = left - PAD * s, y = roundf((HEADER + LABEL + (float)i * MATCH) * s) - offset;
        float row_w = w + 2 * PAD * s, h = roundf(MATCH * s);
        bool hover = ui_hover(x, y, row_w, h), selected = i == v.selected;
        if (ui_clicked(x, y, row_w, h) || (enter && selected)) {
            app_show_manga(manga->title);
            return;
        }
        if (hover || selected)
            draw_highlight(list, x, y, row_w, h, selected);
        const char *name = manga_name(manga);
        char chapters[32] = "";
        if (manga->known)
            snprintf(chapters, sizeof chapters,
                     manga->chapters == 1 ? "%d chapter" : "%d chapters", manga->chapters);
        float chapters_w = text_width(chapters, 13 * s);
        float room = fmaxf(w - chapters_w - 16 * s, 1), title_w = text_width(name, 15 * s);
        text_draw(list, name, left, ui_baseline(y, h, 15 * s), 15 * s,
                  hover || selected ? TEXT_BRIGHT : TEXT_NORMAL, room);
        // Why it is here, if the name does not say so.
        float other_x = title_w + 14 * s;
        if (matches[i].other && room - other_x > 40 * s)
            text_draw(list, matches[i].other, left + other_x, ui_baseline(y, h, 13 * s), 13 * s,
                      TEXT_DIM, room - other_x);
        text_draw(list, chapters, left + w - chapters_w, ui_baseline(y, h, 13 * s), 13 * s,
                  TEXT_DIM, 0);
    }
    char text[400];
    if (found > here) {
        snprintf(text, sizeof text, "and %d more", found - here);
        text_draw(list, text, left, (site_top - 14) * s - offset, 13 * s, TEXT_DIM, w);
    }

    // The label says how it is going.
    const char *site = extractors[0]->name;
    bool busy = search->state == SEARCH_RUNNING || v.ask_at;
    const Book *book = v.for_open_manga ? book_update() : NULL;
    if (!v.typed[strspn(v.typed, " ")])
        snprintf(text, sizeof text, "Type the name of a manga, or paste its address");
    else if (search->state == SEARCH_FAILED && !search->count && !busy)
        snprintf(text, sizeof text, "%s: %s. Press Enter to try again", site, search->error);
    else if (busy && !search->count)
        snprintf(text, sizeof text, "Searching %s...", site);
    else if (search->state == SEARCH_DONE && !search->count)
        snprintf(text, sizeof text, "Nothing found on %s", site);
    else if (book && book->title)
        snprintf(text, sizeof text, "Which of these on %s is \"%.150s\"?", site,
                 library_name(book->title));
    else
        snprintf(text, sizeof text, "On %s", search->state == SEARCH_NONE ? "" : site);
    if (search->state != SEARCH_NONE || busy || !v.typed[0])
        draw_label(list, text, left, site_top * s - offset, w);

    int last = 0, first = search->count;
    float y = results_top;
    for (int i = 0; i < search->count; i++) {
        SearchResult *result = &search->results[i];
        float h = i == open ? open_h : ROW, top = y * s - offset;
        y += h;
        if (top + h * s < HEADER * s || top > (float)list->height)
            continue;
        first = i < first ? i : first;
        last = i + 1;
        bool use;
        bool clicked = draw_result(list, result, i == open, left - PAD * s, roundf(top),
                                   w + 2 * PAD * s, roundf(h * s), dt, &use);
        if (use || (enter && i == open)) {
            ui.clicked = false;
            if (use_result(result))
                return;
            plat_request_redraw();
        } else if (clicked) {
            v.selected = i == open ? -1 : here + i;
            v.show_selected = v.selected >= 0;
            plat_request_redraw();
        }
    }
    search_want_covers(first, last + 4);
    if (search->count) {
        bool failed = search->state == SEARCH_FAILED;
        snprintf(text, sizeof text, "%s", !search->more ? "" : failed ? search->error
                                                              : "Searching for more...");
        draw_label(list, text, left, y * s - offset, w);
        if (last >= search->count - 3 && search->state == SEARCH_DONE)
            search_more();
    }
    ui.has_pointer = pointer;
    draw_header(list, left, w);
    ui_scroll_bar(list, &v.scroll, limit);
}

static void select_item(int index)
{
    v.selected = index < 0 ? -1 : index >= v.count ? v.count - 1 : index;
    v.show_selected = true;
    if (v.selected < 0)
        v.scroll.target = 0;
}

void search_view_event(const Event *event)
{
    if (event->type == EVENT_SCROLL)
        ui_scroll_event(&v.scroll, event);
    if (textbox_event(&v.box, event) || event->type != EVENT_KEY)
        return;
    switch (event->key) {
    case KEY_UP:
        select_item(v.selected - 1);
        break;
    case KEY_DOWN:
        select_item(v.selected + 1);
        break;
    case KEY_PAGE_UP:
        v.scroll.target -= (v.height - HEADER) * 0.85f;
        break;
    case KEY_PAGE_DOWN:
        v.scroll.target += (v.height - HEADER) * 0.85f;
        break;
    case KEY_ENTER:
        if (v.selected >= 0)
            v.enter = true;
        else
            v.now = true;
        break;
    case KEY_F:
        v.box.all = v.box.text[0] != 0;
        break;
    case KEY_BACK:
        go_back();
        break;
    default:
        break;
    }
}
