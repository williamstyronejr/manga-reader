#include "recent.h"
#include "online.h"
#include "remove.h"
#include "settings.h"
#include "store.h"
#include "ui.h"

#include <math.h>
#include <stdio.h>

// Logical units.
#define CARD_W 290.0f // at least
#define CARD_H 112.0f
#define HEADING 18.0f // the size of the text
#define LINE_1 20.0f  // the baseline of the heading
#define CARDS 36.0f   // where they begin
#define LINE_2 (RECENT_HEIGHT - 16.0f) // the baseline of the heading for what is below
#define PAD 10.0f

#define PATIENCE 0.3f // seconds to wait for the first answer

static struct {
    StoredRecents all;
    bool answered;      // at least once for this library
    uint64_t patience;  // until when to wait for that; 0: nobody does yet
    int serial; // of the library that these are for:
    int known[MAX_RECENT], known_count;       // items that are in the library
    int known_places[MAX_RECENT];             // and where

    // The cards in the row.
    int items[MAX_ALSO_WANTED], places[MAX_ALSO_WANTED];
    int count;
    float card_w;
} r = {.serial = -1};

void recent_load(void)
{
    store_load_recent(settings_get()->language, online_knows);
}

void recent_stop(void)
{
    store_free_recent(&r.all);
    r.answered = false;
    r.patience = 0;
    r.serial = -1;
    r.known_count = r.count = 0;
}

// The manga may have been deleted outside of the app.
static void look_up(const Library *library)
{
    r.serial = library->serial;
    r.known_count = 0;
    for (int i = 0; i < r.all.count; i++) {
        const Manga *manga = library_find(r.all.items[i].manga);
        if (!manga)
            continue;
        r.known[r.known_count] = i;
        r.known_places[r.known_count++] = (int)(manga - library->manga);
    }
}

int recent_update(const Library *library, float width)
{
    StoredRecents all;
    bool is_new = store_take_recent(&all);
    if (is_new) {
        store_free_recent(&r.all);
        r.all = all;
        r.answered = true;
    }
    if (is_new || r.serial != library->serial)
        look_up(library);

    // As many as there is room for, all of the same width, also if there are fewer.
    int columns = (int)((width + theme.cover_gap) / (CARD_W + theme.cover_gap));
    columns = columns < 1 ? 1 : columns > MAX_ALSO_WANTED ? MAX_ALSO_WANTED : columns;
    r.card_w = (width - theme.cover_gap * (float)(columns - 1)) / (float)columns;
    r.count = 0;
    for (int i = 0; i < r.known_count && r.count < columns; i++) {
        if (remove_is_going(r.all.items[r.known[i]].manga, NULL))
            continue;
        r.items[r.count] = r.known[i];
        r.places[r.count++] = r.known_places[i];
    }
    return r.count;
}

bool recent_is_unknown(void)
{
    if (r.answered)
        return false;
    if (!r.patience)
        r.patience = ui_seconds_from_now(PATIENCE);
    if (plat_now_ns() >= r.patience)
        return false;
    plat_redraw_at(r.patience);
    return true;
}

int recent_places(const int **places)
{
    *places = r.places;
    return r.count;
}

const char *recent_manga(int card)
{
    return r.all.items[r.items[card]].manga;
}

static void draw_progress(DrawList *list, const StoredRecent *item, float x, float y, float w)
{
    float s = list->scale, h = roundf(4 * s);
    char text[64];
    if (item->over)
        snprintf(text, sizeof text, "Finished. The next one is ready");
    else if (item->pages)
        snprintf(text, sizeof text, "Page %d of %d", item->page + 1, item->pages);
    else
        snprintf(text, sizeof text, "Page %d", item->page + 1);
    text_draw(list, text, x, y - 10 * s, 12 * s, theme.text_dim, w);
    if (!item->pages && !item->over)
        return;
    float done = item->over ? 1 : fminf((float)(item->page + 1) / (float)item->pages, 1);
    Quad bar = {.x = x, .y = y, .w = w, .h = h, .radius = h / 2,
                .color = ui_opacity(theme.text, 0.12f)};
    draw_quad(list, bar);
    bar.w = fmaxf(roundf(w * done), h);
    bar.color = theme.accent;
    draw_quad(list, bar);
}

// What a click does, on top of the cover.
static void draw_play(DrawList *list, Quad cover)
{
    float s = list->scale, size = roundf(34 * s), icon = roundf(18 * s);
    Quad circle = {.x = roundf(cover.x + (cover.w - size) / 2),
                   .y = roundf(cover.y + (cover.h - size) / 2), .w = size, .h = size,
                   .radius = size / 2, .color = theme.accent};
    draw_quad(list, circle);
    icon_draw(list, ICON_PLAY, circle.x + (size - icon) / 2, circle.y + (size - icon) / 2, icon,
              theme.accent_text);
}

static void draw_card(DrawList *list, const StoredRecent *item, Manga *manga, Quad card,
                      bool selected, float dt)
{
    float s = list->scale, pad = roundf(PAD * s);
    bool hover = ui_hover(card.x, card.y, card.w, card.h);
    if (manga->cover.width)
        manga->fade = ui_approach(manga->fade, 1, 10, dt, 0.01f);
    if (selected)
        ui_ring(list, card);
    card.color = ui_card(hover);
    draw_quad(list, card);

    Quad cover = {.x = card.x + pad, .y = card.y + pad, .h = card.h - 2 * pad,
                  .radius = theme_radius(6 * s), .color = theme.card_active};
    cover.w = roundf(cover.h / 1.5f);
    ui_cover(list, cover, &manga->cover, manga->fade, NULL);
    if (hover || selected)
        draw_play(list, cover);

    float x = cover.x + cover.w + roundf(14 * s), w = card.x + card.w - roundf(16 * s) - x;
    heading_draw(list, manga_name(manga), x, card.y + 29 * s, 15 * s, theme.text, w);
    text_draw(list, item->title, x, card.y + 49 * s, 13 * s, theme.text_normal, w);
    draw_progress(list, item, x, roundf(card.y + card.h - 22 * s), w);
}

int recent_draw(DrawList *list, Library *library, float x, float y, int selected, float dt)
{
    float s = list->scale, top = roundf(y + CARDS * s);
    heading_draw(list, "Continue reading", x, y + LINE_1 * s, HEADING * s, theme.text, 0);
    heading_draw(list, "All manga", x, y + LINE_2 * s, HEADING * s, theme.text, 0);
    int clicked = -1;
    for (int i = 0; i < r.count; i++) {
        Quad card = {.x = roundf(x + (float)i * (r.card_w + theme.cover_gap) * s), .y = top,
                     .w = roundf(r.card_w * s), .h = roundf(CARD_H * s),
                     .radius = theme_radius(12 * s)};
        if (ui_clicked(card.x, card.y, card.w, card.h))
            clicked = i;
        draw_card(list, &r.all.items[r.items[i]], &library->manga[r.places[i]], card,
                  i == selected, dt);
    }
    return clicked;
}
