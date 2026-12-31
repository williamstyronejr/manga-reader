#include "settings_view.h"
#include "app.h"
#include "fs.h"
#include "language.h"
#include "library.h"
#include "settings.h"
#include "text.h"
#include "textbox.h"
#include "ui.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Logical units.
#define MARGIN 28.0f
#define COLUMN 820.0f // the widest that everything gets

// What the arrow keys go through.
typedef enum { ROW_FOLDER, ROW_LANGUAGE, ROW_SMOOTH, ROW_LIMIT, ROW_COUNT } Row;

static struct {
    TextBox box;
    const char *error; // about what is in the box, or NULL
    char usual[1200];  // the folder that an empty box stands for
    Row selected;
    bool enter, show_selected; // for the next frame
    Scroll scroll;
    float limit; // of that
} v;

void settings_view_open(void)
{
    const char *path = library_path();
    // Half a path would be another folder.
    textbox_set(&v.box, strlen(path) < sizeof v.box.text ? path : "");
    v.error = NULL;
    v.selected = ROW_FOLDER;
    v.enter = v.show_selected = false;
    v.scroll = (Scroll){0};
    char *usual = fs_default_library();
    snprintf(v.usual, sizeof v.usual, "%s", usual ? usual : "");
    free(usual);
}

static void use_folder(void)
{
    v.error = app_use_library(v.box.text);
    plat_request_redraw();
}

static void select_row(Row row)
{
    v.selected = row;
    v.show_selected = true;
    v.box.idle = row != ROW_FOLDER;
}

// One that takes up this place, in physical pixels. Returns whether it was chosen, by
// click or key.
static bool draw_row(DrawList *list, Row row, float x, float y, float w, float h)
{
    float s = list->scale, more = 14 * s;
    bool hover = ui_hover(x - more, y, w + 2 * more, h), clicked = hover && ui.clicked;
    if (clicked)
        select_row(row);
    if (v.show_selected && v.selected == row) { // whole, if it was not
        float room = 12, bottom = (y + h - (float)list->height) / s + room;
        if (y / s < room)
            v.scroll.target = v.scroll.position + y / s - room;
        else if (bottom > 0)
            v.scroll.target = v.scroll.position + bottom;
        v.show_selected = false;
        plat_request_redraw();
    }
    bool selected = v.selected == row;
    if (selected)
        draw_quad(list, (Quad){.x = x - more, .y = y, .w = w + 2 * more, .h = h,
                               .radius = 10 * s, .color = theme.accent});
    if (selected || hover) {
        float edge = selected ? fmaxf(roundf(s), 1) : 0;
        draw_quad(list, (Quad){.x = x - more + edge, .y = y + edge, .w = w + 2 * (more - edge),
                               .h = h - 2 * edge, .radius = 10 * s - edge,
                               .color = hover ? theme.card : theme.background});
    }
    bool enter = selected && v.enter;
    v.enter = v.enter && !enter;
    return clicked || enter;
}

// Returns whether it was switched. Moves y down to its end; logical units. The warning may
// be "".
static bool draw_switch(DrawList *list, Row row, const char *title, const char *about,
                        const char *warning, bool on, float x, float *y, float w)
{
    float s = list->scale, room = fmaxf(w - 64 * s, 1), top = roundf((*y - v.scroll.position) * s);
    int lines = ui_lines(NULL, about, s, 0, 0, room, 0, 9);
    int warning_lines = ui_lines(NULL, warning, s, 0, 0, room, 0, 9);
    float h = 46 + LINE * (float)(lines + warning_lines);
    bool chosen = draw_row(list, row, x, top, w, roundf(h * s));
    *y += h;
    text_draw(list, title, x, top + 26 * s, 16 * s, theme.text, room);
    ui_lines(list, about, s, x, top + 48 * s, room, theme.text_dim, 9);
    ui_lines(list, warning, s, x, top + (48 + LINE * (float)lines) * s, room, theme.warning, 9);
    float knob = roundf(16 * s), edge = roundf(3 * s);
    float track_w = roundf(40 * s), track_h = knob + 2 * edge;
    float track_x = x + w - track_w, track_y = roundf(top + 12 * s);
    draw_quad(list, (Quad){.x = track_x, .y = track_y, .w = track_w, .h = track_h,
                           .radius = track_h / 2, .color = on ? theme.accent : theme.text_faint});
    draw_quad(list, (Quad){.x = on ? track_x + track_w - edge - knob : track_x + edge,
                           .y = track_y + edge, .w = knob, .h = knob, .radius = knob / 2,
                           .color = on ? theme.accent_text : theme.text_normal});
    return chosen;
}

static void draw_language(DrawList *list, float x, float *y, float w)
{
    float s = list->scale, top = roundf((*y - v.scroll.position) * s);
    const char *name = language_name(settings_get()->language);
    float button_w = ui_menu_button_width("", name, s), button_x = roundf(x + w - button_w);
    float room = fmaxf(w - button_w - 24 * s, 1);
    const char *about = "Chapters show and download in this language. A manga can have its own, which "
                        "is chosen above its chapters.";
    int lines = ui_lines(NULL, about, s, 0, 0, room, 0, 9);
    float h = 46 + LINE * (float)lines;
    bool chosen = draw_row(list, ROW_LANGUAGE, x, top, w, roundf(h * s));
    *y += h;
    text_draw(list, "Preferred language", x, top + 26 * s, 16 * s, theme.text, room);
    ui_lines(list, about, s, x, top + 48 * s, room, theme.text_dim, 9);
    ui_menu_button(list, "", name, button_x, top + 9 * s);
    if (chosen)
        ui_menu_open(button_x, top + roundf(9 * s), button_w, roundf(MENU_BUTTON * s));
}

void settings_language_menu(DrawList *list)
{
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

void settings_view_draw(DrawList *list, float dt)
{
    list->background = theme.background;
    float s = list->scale;
    float column = fmaxf(fminf((float)list->width / s - 2 * MARGIN, COLUMN), 60);
    float left = roundf(((float)list->width / s - column) / 2 * s), w = roundf(column * s);

    const char *back = "\xE2\x86\x90  Library";
    ui_scroll(&v.scroll, v.limit, dt);
    float up = roundf(v.scroll.position * s);
    float x = left - 10 * s, y = 22 * s - up, h = 34 * s, back_w = text_width(back, 14 * s) + 20 * s;
    bool hover = ui_hover(x, y, back_w, h);
    if (hover)
        draw_quad(list, (Quad){.x = x, .y = y, .w = back_w, .h = h, .radius = 8 * s,
                               .color = theme.card});
    text_draw(list, back, left, ui_baseline(y, h, 14 * s), 14 * s,
              hover ? theme.text : theme.text_normal, 0);
    if (ui_clicked(x, y, back_w, h)) {
        app_show_library();
        return;
    }

    text_draw(list, "Settings", left, 104 * s - up, 28 * s, theme.text, w);
    text_draw(list, "Library folder", left, 146 * s - up, 16 * s, theme.text, w);
    text_draw(list, "Your manga are in here, and this is where downloads go.", left,
              168 * s - up, 13 * s, theme.text_normal, w);
    if (ui_clicked(left, roundf(184 * s) - up, w, roundf(44 * s)))
        select_row(ROW_FOLDER);
    if (v.selected == ROW_FOLDER && v.show_selected)
        v.scroll.target = 0;
    textbox_draw(list, &v.box, v.usual, left, roundf(184 * s) - up, w, roundf(44 * s));
    if (ui_button(list, "Use this folder", left, roundf(240 * s) - up)) {
        use_folder();
        return; // maybe another screen shows now
    }
    if (v.error) {
        float error_x = left + ui_button_width("Use this folder", s) + 14 * s;
        text_draw(list, v.error, error_x,
                  ui_baseline(roundf(240 * s) - up, MENU_BUTTON * s, 13 * s), 13 * s, theme.warning,
                  fmaxf(left + w - error_x, 1));
    }

    char usual[1300];
    snprintf(usual, sizeof usual, "Leave it empty for the usual one, %s", v.usual);
    const char *const notes[] = {
        usual,
        "This moves no files. To take your manga along, move their folder first and choose it "
        "here after that.",
        "Downloads that are not finished go on when you come back to the folder they are for.",
    };
    for (int i = 0; i < 3; i++)
        text_draw(list, notes[i], left, (300 + LINE * (float)i) * s - up, 13 * s, theme.text_dim, w);

    float row_y = 364; // logical units
    draw_language(list, left, &row_y, w);
    Settings settings = *settings_get();
    bool changed = false;
    if (draw_switch(list, ROW_SMOOTH, "Smooth scrolling",
                    "While reading, the arrow keys move the page evenly for as long as you hold "
                    "them, and it glides to a stop.",
                    "", settings.smooth_scrolling, left, &row_y, w)) {
        settings.smooth_scrolling = !settings.smooth_scrolling;
        changed = true;
    }
    if (draw_switch(list, ROW_LIMIT, "Limit pages in memory",
                    "On: only the pages around the one you are reading are loaded. They take about "
                    "256 MB at most.\n"
                    "Off: the whole chapter is loaded and stays until you leave it. Most pages take "
                    "5 to 15 MB, so expect 200 to 600 MB for a chapter of 40. Long strips take up "
                    "to 200 MB per page, so a chapter can need several GB.",
                    "Leave this on if your PC has 8 GB of memory or less. Without enough of it "
                    "everything gets slow, and the system may close the app.",
                    !settings.whole_chapter, left, &row_y, w)) {
        settings.whole_chapter = !settings.whole_chapter;
        changed = true;
    }
    if (changed) {
        settings_set(settings);
        plat_request_redraw();
    }
    v.enter = false;

    float limit = fmaxf(row_y + 24 - (float)list->height / s, 0);
    if (limit != v.limit)
        plat_request_redraw();
    v.limit = limit;
    ui_scroll_bar(list, &v.scroll, v.limit);
    settings_language_menu(list);
}

void settings_view_event(const Event *event)
{
    ui_scroll_event(&v.scroll, event);
    if (event->type == EVENT_TEXT && ui_menu_is_open())
        return;
    if (v.selected != ROW_FOLDER) {
        if (event->type == EVENT_KEY && event->key == KEY_ENTER) {
            v.enter = true;
            return;
        }
        if (event->type == EVENT_TEXT && strcmp(event->text, " ") == 0) {
            v.enter = true;
            return;
        }
        if (event->type == EVENT_TEXT || event->type == EVENT_PASTE)
            select_row(ROW_FOLDER); // the only place for that
        else if (event->type == EVENT_KEY && event->key != KEY_UP && event->key != KEY_DOWN &&
                 event->key != KEY_BACK)
            return; // would change the text
    }
    if (event->type == EVENT_PASTE && strlen(event->text) >= sizeof v.box.text) {
        v.error = "That is too long for a folder";
        return;
    }
    if (textbox_event(&v.box, event)) {
        v.error = NULL;
        return;
    }
    if (event->type != EVENT_KEY)
        return;
    if (event->key == KEY_ENTER)
        use_folder();
    else if (event->key == KEY_UP && v.selected > 0)
        select_row(v.selected - 1);
    else if (event->key == KEY_DOWN && v.selected + 1 < ROW_COUNT)
        select_row(v.selected + 1);
    else if (event->key == KEY_BACK)
        app_show_library();
}
