#include "news.h"
#include "download.h"
#include "library.h"
#include "platform.h"
#include "remove.h"
#include "store.h"
#include "ui.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

// Logical units.
#define WIDTH 340.0f
#define EDGE 24.0f // from there to the window
#define TITLE 48.0f
#define ROW 48.0f
#define MORE 26.0f // the line about those that have no room
#define BUTTONS 54.0f
#define PAD 18.0f

enum { MAX_ROWS = 4 };

static struct {
    StoredNews all;
    int64_t announced; // the last offer there was the last time
    bool loading;      // the database has been asked
} n;

void news_load(void)
{
    n.loading = true;
    store_load_news();
}

// The answer on its way does not know yet what has just been saved.
static void saved(void)
{
    if (n.loading)
        store_load_news();
}

void news_stop(void)
{
    store_free_news(&n.all);
    n.announced = 0;
    n.loading = false;
}

bool news_update(void)
{
    StoredNews all;
    if (!store_take_news(&all))
        return false;
    store_free_news(&n.all);
    n.all = all;
    n.loading = false;
    return true;
}

static bool is_same(int a, int b)
{
    return strcmp(n.all.items[a].manga, n.all.items[b].manga) == 0;
}

// Those of one manga are next to each other. Returns where those of the next one start.
static int skip(int first)
{
    int i = first + 1;
    while (i < n.all.count && is_same(first, i))
        i++;
    return i;
}

// Is this something for the panel? The manga may have been deleted outside of the app.
static bool is_untold(const StoredChapterNews *item)
{
    return !item->told && library_find(item->manga) && !remove_is_going(item->manga, NULL);
}

// The news of one manga that belong in the panel.
typedef struct {
    int first, last, count;
} Group;

// Finds the next one, and moves `at` behind it. Returns false if there is none.
static bool next_group(int *at, Group *group)
{
    while (*at < n.all.count) {
        int end = skip(*at);
        *group = (Group){0};
        for (int i = *at; i < end; i++)
            if (is_untold(&n.all.items[i])) {
                group->first = group->count++ ? group->first : i;
                group->last = i;
            }
        *at = end;
        if (group->count)
            return true;
    }
    return false;
}

int news_count(const char *manga)
{
    int count = 0;
    for (int i = 0; i < n.all.count; i++)
        count += strcmp(n.all.items[i].manga, manga) == 0;
    return count;
}

static int count_groups(void)
{
    Group group;
    int count = 0;
    for (int at = 0; next_group(&at, &group);)
        count++;
    return count;
}

bool news_waiting(void)
{
    Group group;
    int at = 0;
    return next_group(&at, &group);
}

static int64_t last_offer(int first, int end)
{
    int64_t last = 0;
    for (int i = first; i < end; i++)
        last = n.all.items[i].offer > last ? n.all.items[i].offer : last;
    return last;
}

void news_told(void)
{
    Group group;
    for (int at = 0; next_group(&at, &group);) {
        store_told_news(n.all.items[group.first].manga, last_offer(group.first, group.last + 1));
        for (int i = group.first; i <= group.last; i++)
            n.all.items[i].told = true;
    }
    saved();
    plat_request_redraw();
}

void news_seen(const char *manga)
{
    for (int first = 0, end; first < n.all.count; first = end) {
        end = skip(first);
        if (strcmp(n.all.items[first].manga, manga) != 0)
            continue;
        store_forget_news(manga, last_offer(first, end));
        memmove(n.all.items + first, n.all.items + end,
                (size_t)(n.all.count - end) * sizeof *n.all.items);
        n.all.count -= end - first;
        saved();
        return;
    }
}

int news_download(void)
{
    int count = 0;
    for (int i = 0; i < n.all.count; i++) {
        StoredChapterNews *item = &n.all.items[i];
        if (item->asked || !is_untold(item) ||
            !download_chapter(item->manga, item->chapter, item->site, item->url, item->offer))
            continue;
        store_add_download(item->manga, item->chapter, item->offer);
        item->asked = true;
        count++;
    }
    saved();
    return count;
}

static void describe(const Group *group, char *text, size_t size)
{
    const StoredChapterNews *last = &n.all.items[group->last];
    if (group->count == 1)
        snprintf(text, size, "%s", last->title);
    else
        snprintf(text, size, "%d new chapters, up to %s", group->count, last->chapter);
}

// Copies the beginning of a text without cutting a letter in half.
static void copy_start(char *to, size_t size, const char *from)
{
    size_t length = strlen(from);
    if (length >= size)
        for (length = size - 1; length && ((unsigned char)from[length] & 0xC0) == 0x80;)
            length--;
    memcpy(to, from, length);
    to[length] = 0;
}

void news_announce(bool aloud)
{
    enum { LINES = 3 };
    char text[LINES * 260 + 40] = "";
    int64_t before = n.announced;
    n.announced = last_offer(0, n.all.count);
    if (!aloud)
        return;
    Group group;
    size_t used = 0;
    int count = 0;
    for (int at = 0; next_group(&at, &group);) {
        if (last_offer(group.first, group.last + 1) <= before)
            continue;
        if (count++ >= LINES)
            continue;
        char about[1200], name[100], chapter[140];
        describe(&group, about, sizeof about);
        copy_start(chapter, sizeof chapter, about);
        copy_start(name, sizeof name, library_name(n.all.items[group.first].manga));
        used += (size_t)snprintf(text + used, sizeof text - used, "%s%s: %s", used ? "\n" : "",
                                 name, chapter);
    }
    if (count > LINES)
        snprintf(text + used, sizeof text - used, "\nand %d more manga", count - LINES);
    if (count)
        plat_notify("New chapters", text);
}

// ---------------------------------------------------------------- Panel

static bool can_download(void)
{
    for (int i = 0; i < n.all.count; i++)
        if (!n.all.items[i].asked && is_untold(&n.all.items[i]))
            return true;
    return false;
}

static int rows_with_room(const DrawList *list, int groups)
{
    int room = (int)(((float)list->height / list->scale - 2 * EDGE - TITLE - MORE - BUTTONS) / ROW);
    room = room < 1 ? 1 : room > MAX_ROWS ? MAX_ROWS : room;
    return groups < room ? groups : room;
}

Quad news_panel(const DrawList *list)
{
    int groups = n.all.count ? count_groups() : 0;
    if (!groups)
        return (Quad){0};
    float s = list->scale;
    int rows = rows_with_room(list, groups);
    float h = TITLE + ROW * (float)rows + (groups > rows ? MORE : 0) +
              (can_download() ? BUTTONS : 10);
    Quad panel = {.w = roundf(fminf(WIDTH * s, (float)list->width - 2 * EDGE * s)),
                  .h = roundf(h * s)};
    panel.x = (float)list->width - panel.w - roundf(EDGE * s);
    panel.y = (float)list->height - panel.h - roundf(EDGE * s);
    return panel;
}

NewsAction news_draw(DrawList *list, const char **manga)
{
    Quad p = news_panel(list);
    if (p.w <= 0)
        return NEWS_NOTHING;
    float s = list->scale, left = p.x + PAD * s, room = fmaxf(p.w - 2 * PAD * s, 1);
    NewsAction action = NEWS_NOTHING;
    ui_panel(list, p.x, p.y, p.w, p.h, theme_radius(16 * s), 1);
    heading_draw(list, "New chapters", left, p.y + 31 * s, 16 * s, theme.text, room - 30 * s);

    // A cross, to close it.
    float size = roundf(30 * s), x = p.x + p.w - size - roundf(9 * s), y = p.y + roundf(10 * s);
    bool hover = ui_hover(x, y, size, size);
    if (hover)
        draw_quad(list, (Quad){.x = x, .y = y, .w = size, .h = size,
                               .radius = theme_radius(8 * s), .color = ui_panel_selected()});
    icon_draw(list, ICON_CLOSE, x + (size - roundf(18 * s)) / 2, y + (size - roundf(18 * s)) / 2,
              roundf(18 * s), hover ? theme.text : theme.text_normal);
    if (ui_clicked(x, y, size, size))
        action = NEWS_CLOSE;

    int groups = count_groups(), rows = rows_with_room(list, groups), row = 0;
    y = p.y + roundf(TITLE * s);
    Group group;
    for (int at = 0; row < rows && next_group(&at, &group); row++, y += roundf(ROW * s)) {
        const char *folder = n.all.items[group.first].manga;
        float w = p.w - roundf(16 * s), h = roundf(ROW * s);
        x = p.x + roundf(8 * s);
        hover = ui_hover(x, y, w, h);
        if (hover)
            draw_quad(list, (Quad){.x = x, .y = y, .w = w, .h = h, .radius = theme_radius(8 * s),
                                   .color = ui_panel_selected()});
        char about[1200];
        describe(&group, about, sizeof about);
        text_draw(list, library_name(folder), left, y + 20 * s, 14 * s, theme.text, room);
        text_draw(list, about, left, y + 38 * s, 12 * s, theme.text_normal, room);
        if (ui_clicked(x, y, w, h)) {
            *manga = folder;
            action = NEWS_OPEN;
        }
    }
    if (groups > rows) {
        char more[60];
        snprintf(more, sizeof more, "and %d more manga", groups - rows);
        text_draw(list, more, left, y + 17 * s, 12 * s, theme.text_dim, room);
        y += roundf(MORE * s);
    }
    ui.on_light = true; // the panel has nearly the color of a button
    if (can_download() && ui_button(list, ICON_DOWNLOAD, "Download", left, y + roundf(8 * s)))
        action = NEWS_DOWNLOAD;
    ui.on_light = false;
    return action;
}
