#include "settings_view.h"
#include "app.h"
#include "config.h"
#include "fs.h"
#include "language.h"
#include "library.h"
#include "settings.h"
#include "textbox.h"
#include "ui.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Logical units.
#define COLUMN 860.0f // the widest that everything gets
#define INSIDE 20.0f  // from the edge of a card to what is on it
#define ABOVE 7.0f    // and above a row
#define TILE 136.0f   // the narrowest picture of a theme
#define TILE_GAP 16.0f
#define TILE_NAME 30.0f // the height of the line below it

// What the arrow keys go through.
typedef enum {
    ROW_FOLDER,
    ROW_LANGUAGE,
    ROW_UPDATES,
    ROW_FETCH,
    ROW_SMOOTH,
    ROW_LIMIT,
    ROW_THEME,
    ROW_CONFIG,
    ROW_COUNT
} Row;

typedef struct {
    char name[64];
    Theme looks;
} Preview;

static struct {
    TextBox box;
    const char *error; // about what is in the box, or NULL
    char usual[1200];  // the folder that an empty box stands for
    char config[1200]; // the path of that file
    bool has_config;   // there is such a file
    Preview themes[60];
    int theme_count;
    Row selected;
    bool enter, show_selected; // for the next frame
    Scroll scroll;
    float limit; // of that
} v;

// The user may have edited them since the last time.
static void load_themes(void)
{
    uint64_t size, modified;
    v.has_config = fs_stat(v.config, &size, &modified);
    v.theme_count = 0;
    FsList names;
    config_themes(&names);
    for (int i = 0; i < names.count && v.theme_count < (int)(sizeof v.themes / sizeof *v.themes); i++) {
        Preview *preview = &v.themes[v.theme_count++];
        snprintf(preview->name, sizeof preview->name, "%s", names.entries[i].name);
        preview->looks = config_preview(preview->name);
    }
    fs_list_free(&names);
}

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
    char *folder = fs_config_dir(), *config = folder ? fs_join(folder, "config") : NULL;
    snprintf(v.config, sizeof v.config, "%s", config ? config : "");
    free(config);
    free(folder);
    load_themes();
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

// Scrolls until the row is there as a whole, if that was asked for.
static void show_row(const DrawList *list, Row row, float y, float h)
{
    if (!v.show_selected || v.selected != row)
        return;
    float s = list->scale, room = 12, bottom = (y + h - (float)list->height) / s + room;
    if (y / s < room)
        v.scroll.target = v.scroll.position + y / s - room;
    else if (bottom > 0)
        v.scroll.target = v.scroll.position + bottom;
    v.show_selected = false;
    plat_request_redraw();
}

// At the left of the row that is selected.
static void draw_mark(DrawList *list, Row row, float x, float y, float h)
{
    float s = list->scale;
    if (v.selected == row)
        draw_quad(list, (Quad){.x = x - 12 * s, .y = y + 14 * s, .w = 3 * s, .h = h - 28 * s,
                               .radius = 1.5f * s, .color = theme.accent});
}

// One that takes up this place, in physical pixels. Returns whether it was chosen, by
// click or key.
static bool draw_row(DrawList *list, Row row, float x, float y, float w, float h)
{
    float s = list->scale, more = 12 * s;
    bool hover = ui_hover(x - more, y, w + 2 * more, h), clicked = hover && ui.clicked;
    if (clicked)
        select_row(row);
    show_row(list, row, y, h);
    bool selected = v.selected == row;
    if (selected || hover)
        draw_quad(list, (Quad){.x = x - more, .y = y, .w = w + 2 * more, .h = h,
                               .radius = theme_radius(9 * s),
                               .color = ui_opacity(theme.text, hover ? 0.07f : 0.05f)});
    draw_mark(list, row, x, y, h);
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
    float h = 42 + LINE * (float)(lines + warning_lines);
    bool chosen = draw_row(list, row, x, top, w, roundf(h * s));
    *y += h;
    text_draw(list, title, x, top + 25 * s, 15 * s, theme.text, room);
    ui_lines(list, about, s, x, top + 46 * s, room, theme.text_dim, 9);
    ui_lines(list, warning, s, x, top + (46 + LINE * (float)lines) * s, room, theme.warning, 9);
    float knob = roundf(18 * s), edge = roundf(3 * s);
    float track_w = roundf(42 * s), track_h = knob + 2 * edge;
    float track_x = x + w - track_w, track_y = roundf(top + (h * s - track_h) / 2);
    draw_quad(list, (Quad){.x = track_x, .y = track_y, .w = track_w, .h = track_h,
                           .radius = track_h / 2, .color = on ? theme.accent : theme.text_faint});
    draw_quad(list, (Quad){.x = on ? track_x + track_w - edge - knob : track_x + edge,
                           .y = track_y + edge, .w = knob, .h = knob, .radius = knob / 2,
                           .color = on                 ? theme.accent_text
                                    : theme_is_light() ? theme.background : theme.text});
    return chosen;
}

// A card with a title above it. What is drawn until end_card lies on it. Both move y on;
// logical units.
typedef struct {
    int quad; // the position in the list, because it gets its height at the end; -1: not there
} Card;

static Card begin_card(DrawList *list, const char *title, float x, float *y, float w)
{
    float s = list->scale;
    heading_draw(list, title, x, roundf((*y + 17 - v.scroll.position) * s), 15 * s, theme.text_normal, w);
    *y += 30;
    Card card = {list->count};
    draw_quad(list, (Quad){.x = x, .y = roundf((*y - v.scroll.position) * s), .w = w, .h = 10000 * s,
                           .radius = theme_radius(14 * s), .color = theme.surface});
    if (list->count == card.quad)
        card.quad = -1; // below the window
    *y += ABOVE;
    return card;
}

static void end_card(DrawList *list, Card card, float *y)
{
    float s = list->scale;
    *y += ABOVE;
    if (card.quad >= 0)
        list->quads[card.quad].h = roundf((*y - v.scroll.position) * s) - list->quads[card.quad].y;
    *y += 28;
}

// Between two rows on the same card.
static void draw_line(DrawList *list, float x, float y, float w)
{
    ui_line(list, x, roundf((y - v.scroll.position) * list->scale), w);
}

static void draw_language(DrawList *list, float x, float *y, float w)
{
    const char *about = "Of the chapters that show and download. A manga can have its own, which is "
                        "chosen on its page.";
    const char *value = language_name(settings_get()->language);
    float s = list->scale, top = roundf((*y - v.scroll.position) * s), button_y;
    float button_w = ui_menu_button_width("", value, s), button_x = roundf(x + w - button_w);
    float room = fmaxf(w - button_w - 24 * s, 1);
    int lines = ui_lines(NULL, about, s, 0, 0, room, 0, 9);
    float h = 42 + LINE * (float)lines;
    bool chosen = draw_row(list, ROW_LANGUAGE, x, top, w, roundf(h * s));
    *y += h;
    button_y = roundf(top + (h - MENU_BUTTON) / 2 * s);
    text_draw(list, "Preferred language", x, top + 25 * s, 15 * s, theme.text, room);
    ui_lines(list, about, s, x, top + 46 * s, room, theme.text_dim, 9);
    ui_menu_button(list, "", value, button_x, button_y);
    if (chosen)
        ui_menu_open(button_x, button_y, button_w, roundf(MENU_BUTTON * s));
}

static void choose_theme(const char *name)
{
    Settings settings = *settings_get();
    snprintf(settings.theme, sizeof settings.theme, "%s", name);
    settings_set(settings);
    config_reload();
}

static void choose_next_theme(int step)
{
    if (config_picks_theme())
        return;
    for (int i = 0; i < v.theme_count; i++)
        if (strcmp(v.themes[i].name, config_theme()) == 0) {
            if (i + step >= 0 && i + step < v.theme_count)
                choose_theme(v.themes[i + step].name);
            v.show_selected = true;
            return;
        }
    if (v.theme_count) // the file of the one that was chosen is gone
        choose_theme(v.themes[0].name);
}

// The app in small, as this theme would have it.
static void draw_preview(DrawList *list, const Theme *t, Quad box)
{
    float s = list->scale, line = fmaxf(floorf(s), 1), round = t->corner_radius / 8;
    draw_quad(list, (Quad){.x = box.x - line, .y = box.y - line, .w = box.w + 2 * line,
                           .h = box.h + 2 * line, .radius = box.radius + line,
                           .color = ui_opacity(theme.text, 0.16f)});
    box.color = t->background;
    draw_quad(list, box);

    // The sidebar has the round corners of the picture on one side only.
    float side = t->sidebar_size == SIDEBAR_HIDDEN ? 0 : roundf(box.w * 0.24f);
    float side_x = t->sidebar_right ? box.x + box.w - side : box.x;
    if (side > 0) {
        draw_quad(list, (Quad){.x = side_x, .y = box.y, .w = side, .h = box.h, .radius = box.radius,
                               .color = t->sidebar});
        float half = roundf(side / 2);
        draw_quad(list, (Quad){.x = t->sidebar_right ? side_x : side_x + half, .y = box.y,
                               .w = side - half, .h = box.h, .color = t->sidebar});
    }
    for (int i = 0; side > 0 && i < 3; i++) {
        float edge = roundf(5 * s), h = roundf(8 * s);
        Quad item = {.x = side_x + edge, .y = box.y + roundf((8 + 12 * (float)i) * s),
                     .w = side - 2 * edge, .h = h, .radius = 2.5f * s * round,
                     .color = i ? t->sidebar : t->sidebar_selected};
        draw_quad(list, item);
        draw_quad(list, (Quad){.x = item.x + 3 * s, .y = item.y + 3 * s, .w = item.w * 0.6f,
                               .h = h - 6 * s, .radius = s, .color = i ? t->text_dim : t->accent});
    }

    // A title, and covers below it.
    float x = (t->sidebar_right ? box.x : box.x + side) + roundf(9 * s);
    float w = box.w - side - 2 * roundf(9 * s), y = box.y + roundf(10 * s);
    draw_quad(list, (Quad){.x = x, .y = y, .w = roundf(w * 0.45f), .h = roundf(5 * s),
                           .radius = 2.5f * s, .color = t->text});
    y += roundf(12 * s);
    float gap = roundf(5 * s), cover_w = floorf((w - 2 * gap) / 3), cover_h = roundf(cover_w * 1.4f);
    for (int i = 0; i < 3; i++) {
        float cover_x = x + (float)i * (cover_w + gap);
        draw_quad(list, (Quad){.x = cover_x, .y = y, .w = cover_w, .h = cover_h,
                               .radius = 3 * s * round,
                               .color = i == 1 ? theme_mix(t->card, t->accent, 550) : t->card_active});
        draw_quad(list, (Quad){.x = cover_x, .y = y + cover_h + roundf(4 * s),
                               .w = roundf(cover_w * 0.8f), .h = roundf(3 * s), .radius = 1.5f * s,
                               .color = t->text_dim});
    }

    // And something on top of those, to show what panels are made of.
    Quad panel = {.w = roundf(w * 0.62f), .h = roundf(26 * s), .radius = 5 * s * round,
                  .color = t->glass ? ui_opacity(t->panel, 0.55f) : t->panel};
    panel.x = x + w - panel.w + roundf(3 * s);
    panel.y = box.y + box.h - panel.h - roundf(6 * s);
    draw_quad(list, (Quad){.x = panel.x - line, .y = panel.y - line, .w = panel.w + 2 * line,
                           .h = panel.h + 2 * line, .radius = panel.radius + line,
                           .color = t->glass ? ui_opacity(t->text, 0.25f) : t->panel_border});
    draw_quad(list, panel);
    draw_quad(list, (Quad){.x = panel.x + 6 * s, .y = panel.y + 6 * s, .w = panel.w * 0.6f,
                           .h = roundf(3 * s), .radius = 1.5f * s, .color = t->text_normal});
    draw_quad(list, (Quad){.x = panel.x + 6 * s, .y = panel.y + 13 * s, .w = panel.w * 0.35f,
                           .h = roundf(7 * s), .radius = 2.5f * s * round, .color = t->accent});
}

static void draw_themes(DrawList *list, float x, float top, int columns, float tile_w, float tile_h)
{
    float s = list->scale;
    const char *chosen = NULL;
    for (int i = 0; i < v.theme_count; i++) {
        const Preview *preview = &v.themes[i];
        Quad box = {.x = roundf(x + (float)(i % columns) * (tile_w + TILE_GAP) * s),
                    .y = roundf(top + (float)(i / columns) * (tile_h + TILE_NAME + TILE_GAP) * s),
                    .w = roundf(tile_w * s), .h = roundf(tile_h * s), .radius = theme_radius(9 * s)};
        float all_h = box.h + TILE_NAME * s;
        bool used = strcmp(preview->name, config_theme()) == 0;
        bool hover = ui_hover(box.x, box.y, box.w, all_h);
        if (used)
            ui_ring(list, box);
        draw_preview(list, &preview->looks, box);
        if (ui_clicked(box.x, box.y, box.w, all_h))
            chosen = preview->name;
        float icon = used ? roundf(16 * s) : 0, base = box.y + box.h + 22 * s;
        text_draw(list, preview->name, box.x, base, 13 * s, used || hover ? theme.text : theme.text_normal,
                  box.w - icon);
        if (used)
            icon_draw(list, ICON_CHECK, box.x + box.w - icon, roundf(base - 13 * s), icon, theme.accent);
    }
    if (chosen) {
        select_row(ROW_THEME);
        choose_theme(chosen);
    }
}

static void draw_theme(DrawList *list, float x, float *y, float w)
{
    float s = list->scale, top = roundf((*y - v.scroll.position) * s), width = w / s;
    bool fixed = config_picks_theme();
    int columns = (int)((width + TILE_GAP) / (TILE + TILE_GAP));
    columns = columns < 1 ? 1 : columns;
    float tile_w = (width - TILE_GAP * (float)(columns - 1)) / (float)columns;
    float tile_h = roundf(tile_w * 0.64f);
    int rows = (v.theme_count + columns - 1) / columns;
    char about[200];
    snprintf(about, sizeof about, fixed ? "Your config file chooses it: %s"
                                        : "How the app looks. The left and right keys go through them.",
             config_theme());
    float h = fixed ? 60 : 68 + (float)rows * (tile_h + TILE_NAME + TILE_GAP) - TILE_GAP + 10;
    show_row(list, ROW_THEME, top, roundf(h * s));
    draw_mark(list, ROW_THEME, x, top, roundf(60 * s));
    text_draw(list, "Theme", x, top + 25 * s, 15 * s, theme.text, w);
    text_draw(list, about, x, top + 46 * s, 13 * s, theme.text_dim, w);
    if (!fixed)
        draw_themes(list, x, top + roundf(68 * s), columns, tile_w, tile_h);
    *y += h;
}

// Everything in it is commented out, so it changes nothing yet.
static void make_config(void)
{
    uint64_t size, modified;
    char message[1300];
    bool ok = fs_stat(v.config, &size, &modified); // somebody may have been faster
    if (!ok && v.config[0]) {
        char *text = config_template(), *folder = fs_config_dir();
        if (folder)
            fs_make_dirs(folder);
        ok = text && fs_write(v.config, text, strlen(text));
        free(text);
        free(folder);
    }
    snprintf(message, sizeof message,
             ok ? "Open this file in a text editor: %s" : "This file cannot be made: %s", v.config);
    ui_say(message, false);
    v.has_config = ok;
}

static void draw_config(DrawList *list, float x, float *y, float w)
{
    float s = list->scale, top = roundf((*y - v.scroll.position) * s);
    const char *make = "Make this file";
    float button_w = v.has_config ? 0 : ui_button_width(ICON_ADD, make, s);
    float room = fmaxf(w - button_w - (v.has_config ? 0 : 24 * s), 1);
    char about[1300];
    snprintf(about, sizeof about, "To change these, and more, edit %s", v.config);
    int lines = ui_lines(NULL, about, s, 0, 0, room, 0, 9);
    float h = 42 + LINE * (float)lines;
    bool chosen = draw_row(list, ROW_CONFIG, x, top, w, roundf(h * s));
    *y += h;
    text_draw(list, "Single colors and sizes", x, top + 25 * s, 15 * s, theme.text, room);
    ui_lines(list, about, s, x, top + 46 * s, room, theme.text_dim, 9);
    if (v.has_config)
        return;
    ui_button(list, ICON_ADD, make, roundf(x + w - button_w), roundf(top + (h - MENU_BUTTON) / 2 * s));
    if (chosen)
        make_config();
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
    float left = roundf(MARGIN * s), w = roundf(column * s);

    ui_scroll(&v.scroll, v.limit, dt);
    float up = roundf(v.scroll.position * s);
    if (theme.sidebar_size == SIDEBAR_HIDDEN) { // otherwise that leads back
        if (ui_back(list, "Library", left, roundf(28 * s) - up, w)) {
            app_show_library();
            return;
        }
    } else {
        heading_draw(list, "Settings", left, TITLE_LINE * s - up, TITLE_SIZE * s, theme.text, w);
    }

    float y = 82, x = left + roundf(INSIDE * s), room = w - 2 * roundf(INSIDE * s); // y: logical units
    Card card = begin_card(list, "Library", left, &y, w);
    float top = roundf(y * s) - up, box_y = top + roundf(58 * s), box_h = roundf(44 * s);
    text_draw(list, "Folder", x, top + 25 * s, 15 * s, theme.text, room);
    text_draw(list, "Your manga are in here, and this is where downloads go.", x, top + 46 * s,
              13 * s, theme.text_dim, room);
    const char *use = "Use this folder";
    float use_w = ui_button_width(ICON_FOLDER, use, s);
    bool beside = room > 420 * s; // the button goes next to the box
    float box_w = beside ? room - use_w - roundf(10 * s) : room;
    float use_x = beside ? x + box_w + roundf(10 * s) : x;
    float use_y = beside ? box_y + roundf((box_h - roundf(MENU_BUTTON * s)) / 2) : box_y + roundf(54 * s);
    if (ui_clicked(x, box_y, box_w, box_h))
        select_row(ROW_FOLDER);
    if (v.selected == ROW_FOLDER && v.show_selected)
        v.scroll.target = 0;
    textbox_draw(list, &v.box, ICON_NONE, v.usual, x, box_y, box_w, box_h);
    if (ui_button(list, ICON_FOLDER, use, use_x, use_y)) {
        use_folder();
        return; // maybe another screen shows now
    }
    y += beside ? 112 : 154;
    char about[1500];
    snprintf(about, sizeof about, "Leave it empty for the usual one, %s. This moves no files: to take "
             "your manga along, move their folder first and choose it here after that.", v.usual);
    const char *note = v.error ? v.error : about;
    y += LINE * (float)ui_lines(list, note, s, x, roundf((y + 12) * s) - up, room,
                                v.error ? theme.warning : theme.text_dim, 9) + 12;
    draw_line(list, x, y, room);
    draw_language(list, x, &y, room);
    end_card(list, card, &y);

    Settings settings = *settings_get();
    bool changed = false;
    card = begin_card(list, "New chapters", left, &y, w);
    if (draw_switch(list, ROW_UPDATES, "Look for new chapters",
                    "When you open the app, and twice a day while it stays open. F5 in the library "
                    "does that at any time.",
                    "", !settings.no_updates, x, &y, room)) {
        settings.no_updates = !settings.no_updates;
        changed = true;
    }
    draw_line(list, x, y, room);
    if (draw_switch(list, ROW_FETCH, "Download new chapters",
                    "Without asking. Otherwise the app only tells you about them.",
                    "", settings.fetch_new, x, &y, room)) {
        settings.fetch_new = !settings.fetch_new;
        changed = true;
    }
    end_card(list, card, &y);

    card = begin_card(list, "Reading", left, &y, w);
    if (draw_switch(list, ROW_SMOOTH, "Smooth scrolling",
                    "The arrow keys move the page evenly for as long as you hold them, and it "
                    "glides to a stop.",
                    "", settings.smooth_scrolling, x, &y, room)) {
        settings.smooth_scrolling = !settings.smooth_scrolling;
        changed = true;
    }
    draw_line(list, x, y, room);
    if (draw_switch(list, ROW_LIMIT, "Limit pages in memory",
                    "Loads only the pages around the one you are reading, which take about 256 MB at "
                    "most. Without it the whole chapter stays loaded: 200 to 600 MB for most, and "
                    "several GB for long strips.",
                    settings.whole_chapter ? "Switch this on if your PC has 8 GB of memory or less. "
                                             "Without enough of it everything gets slow, and the "
                                             "system may close the app." : "",
                    !settings.whole_chapter, x, &y, room)) {
        settings.whole_chapter = !settings.whole_chapter;
        changed = true;
    }
    end_card(list, card, &y);
    if (changed) {
        settings_set(settings);
        plat_request_redraw();
    }
    card = begin_card(list, "Appearance", left, &y, w);
    draw_theme(list, x, &y, room);
    draw_line(list, x, y, room);
    draw_config(list, x, &y, room);
    end_card(list, card, &y);
    v.enter = false;

    float limit = fmaxf(y + 4 - (float)list->height / s, 0);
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
    if (v.selected == ROW_THEME && event->type == EVENT_KEY &&
        (event->key == KEY_LEFT || event->key == KEY_RIGHT)) {
        choose_next_theme(event->key == KEY_RIGHT ? 1 : -1);
        return;
    }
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
