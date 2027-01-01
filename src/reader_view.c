#include "reader_view.h"
#include "app.h"
#include "book.h"
#include "detail_view.h"
#include "library.h"
#include "settings.h"
#include "shortcuts.h"
#include "ui.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

// Logical units.
#define BAR 48.0f
#define STEP 120.0f       // one press of an arrow key
#define SPEED 18.0f       // how fast scrolling gets to where it should: ui_approach
#define SMOOTH_SPEED 12.0f // the same with smooth scrolling
#define STRIP_WIDTH 800.0f
#define DRAG_START 6.0f   // less movement than this is a click
#define PUSH 150.0f       // how far a finger scrolls past the edge to turn the page
#define SWIPE 60.0f       // how far it moves to the side for that
#define SWIPE_SPEED 500.0f // per second; or how fast

#define STRIP_SHAPE 2.5f  // height by width from which a single page is a strip to scroll
#define USUAL_SHAPE 1.5f  // height by width of a page that has yet to load
#define MAX_ZOOM 8.0f
#define MIN_STRIP_ZOOM 0.3f
#define FINGER_PAUSE_NS 150000000u // without scrolling: the next one is a new gesture
#define FADE 0.67f // seconds that the title bar and the page number take to go away
#define SAVE_NS 1000000000u // between two saves while scrolling
#define EDGE_PAUSE_NS 250000000u // rest needed at the edge before scrolling on turns the page

// What is on screen is called the sheet: a page, two pages side by side, or, as a
// strip, all pages of the chapter. Positions on it are in pixels of the page, or,
// for a strip, in widths of the strip, so that they stay right when the size of
// the window or the zoom changes.
static struct {
    int page;     // where the sheet starts; may be past the end until the pages are
                  // known. For a strip, the page at the top of the window.
    bool ending;  // the sheet was reached going backwards: `page` is the last page on
                  // it, and it starts at the bottom
    bool alone;   // show no second page next to this one
    float start;  // otherwise, how far down the page the window starts, 0 to 1
    bool placed;  // x and y are right for this sheet
    float zoom;   // 1: the sheet fits the window, or its width if it scrolls
    float x, y, target_y; // top left corner of the window; y moves to target_y
    float shape;          // strip: height by width of pages that have yet to load
    float top_shape;      // strip: what that was for `page`, 0 if unknown

    bool resume;     // go where the user left off, once that is known
    int64_t session; // when the chapter was opened
    bool jumped;     // to the end of the chapter, which does not make it read
    Progress now;    // where we are
    bool unsaved;    // which has yet to be saved
    uint64_t saved;  // when that was last done

    uint64_t bar, note;  // when the title bar and the page number are gone
    bool bar_live;       // the title bar was visible in the last frame, for clicks
    bool on_bar;         // the pointer was on it, which keeps it there
    const char *message; // shown instead of the page number
    bool help;           // the list of shortcuts is open, and gets all keys and clicks

    bool pressed, dragged;
    float press_x, press_y, drag_x, drag_y; // physical pixels
    float push;         // see PUSH
    bool turned;        // by this finger gesture
    bool pinched;       // it had two fingers, so what is left of it turns no page
    uint64_t last_push;
    uint64_t last_move; // when the sheet was last scrolled
    float swiped, drifted; // by the finger on the screen: to the side, up and down
    bool gliding;       // after a flick
    int held;           // smooth scrolling: down (1) or up (-1) until the key is let go

    // From the last frame, for events.
    float s, window_w, window_h;
    int first, last;             // pages on screen
    float fit, scale;            // screen pixels per position, without and with zoom
    float limit_x, min_y, max_y; // bounds of x and y
    float left, top;             // of the sheet on screen
} v;

static void show_page(int page, bool ending)
{
    v.page = v.first = v.last = page;
    v.ending = ending;
    v.alone = v.placed = false;
    v.start = 0;
    v.top_shape = 0;
    v.limit_x = v.min_y = v.max_y = 0;
    v.scale = 0;
    v.note = ui_seconds_from_now(1.3f);
    v.message = NULL;
}

static void save(void)
{
    if (v.unsaved)
        book_save(v.now, v.session);
    v.unsaved = false;
    v.saved = plat_now_ns();
}

static void open_chapter(int chapter)
{
    save();
    v.session = store_now();
    v.now = (Progress){.page = -1}; // nowhere yet
    book_read(chapter);
}

void reader_view_open(int chapter)
{
    memset(&v, 0, sizeof v);
    v.zoom = 1;
    v.shape = USUAL_SHAPE;
    open_chapter(chapter);
    show_page(0, false);
    v.resume = true;
    v.bar = ui_seconds_from_now(2);
}

void reader_view_close(void)
{
    save();
}

static float between(float value, float low, float high)
{
    return fmaxf(low, fminf(value, high));
}

// ---------------------------------------------------------------- Drawing pages

static bool settled(const Page *page)
{
    return page->state == PAGE_LOADED || page->state == PAGE_BROKEN;
}

// Fills the box with the page, or with something in its place. The box must be
// in whole pixels, so that neighbours meet without a seam.
static void draw_page(DrawList *list, Book *book, int index, float x, float y, float w, float h)
{
    Page *page = &book->pages[index];
    float s = v.s, middle = y + h / 2;
    if (page->state == PAGE_BROKEN) {
        const char *text = "This page cannot be shown";
        float room = w - 24 * s, text_w = fminf(text_width(text, 18 * s), room);
        float name_w = fminf(text_width(page->name, 13 * s), room);
        text_draw(list, text, x + (w - text_w) / 2, middle - 8 * s, 18 * s, theme.text_normal, room);
        text_draw(list, page->name, x + (w - name_w) / 2, middle + 18 * s, 13 * s, theme.text_dim, room);
    } else if (page->state != PAGE_LOADED) {
        char number[16];
        snprintf(number, sizeof number, "%d", index + 1);
        text_draw(list, number, x + (w - text_width(number, 56 * s)) / 2, middle + 20 * s, 56 * s,
                  theme.text_faint, 0);
    }
    int row = 0;
    for (int i = 0; i < page->part_count; i++) {
        Image *part = &page->parts[i];
        float top = y + roundf(h * (float)row / (float)page->height);
        row += part->height;
        float bottom = y + roundf(h * (float)row / (float)page->height);
        draw_prepare(list, part);
        draw_quad(list, (Quad){.x = x, .y = top, .w = w, .h = bottom - top,
                               .color = 0xFF000000, .kind = QUAD_IMAGE, .image = part});
    }
}

// Gives the GPU the pages around first and last ahead of time, nearest first.
static void prepare(DrawList *list, Book *book, int first, int last, int before, int after)
{
    for (int i = 1; i <= before || i <= after; i++) {
        int near[] = {i <= after ? last + i : -1, i <= before ? first - i : -1};
        for (int k = 0; k < 2; k++)
            if (near[k] >= 0 && near[k] < book->page_count)
                for (int part = 0; part < book->pages[near[k]].part_count; part++)
                    draw_prepare(list, &book->pages[near[k]].parts[part]);
    }
}

// Moves x and y towards where they should be, within the bounds.
static void move(float dt)
{
    v.x = between(v.x, 0, v.limit_x);
    v.target_y = between(v.target_y, v.min_y, v.max_y);
    float speed = v.gliding                            ? GLIDE
                  : settings_get()->smooth_scrolling ? SMOOTH_SPEED : SPEED;
    v.y = ui_approach(v.y, v.target_y, speed, dt, 0.4f / v.scale);
    v.gliding = v.gliding && v.y != v.target_y;
    v.y = between(v.y, v.min_y, v.max_y);
}

// Reading starts on the right if that is the direction.
static float start_x(void)
{
    return settings_get()->right_to_left ? v.limit_x : 0;
}

// Wide pages are usually two pages already, and strips do not fit next to others.
static bool goes_alone(const Page *page)
{
    return page->state != PAGE_LOADED || page->width > page->height ||
           (float)page->height > (float)page->width * STRIP_SHAPE;
}

static void draw_sheet(DrawList *list, Book *book, float dt)
{
    bool dual = settings_get()->view == VIEW_DUAL;
    int first = v.page, last = v.page;
    if (dual && v.ending && first > 0)
        first--;
    else if (dual && !v.ending && !v.alone && last + 1 < book->page_count)
        last++;
    int before = dual ? 2 : 1, after = 2;
    book_want(first, last, before, after);

    // Whether two pages go together only shows once both are there.
    if (!settled(&book->pages[first]) || !settled(&book->pages[last])) {
        v.first = first;
        v.last = last;
        draw_page(list, book, first, 0, 0, v.window_w, v.window_h);
        return;
    }
    if (first < last && (goes_alone(&book->pages[first]) || goes_alone(&book->pages[last])))
        first = last = v.page;
    if (dual && v.ending) {
        // From now on this is a sheet like any other. A page that is alone has to
        // stay so, because the one after it was on the sheet we came from.
        v.page = first;
        v.alone = first == last;
    }
    v.first = first;
    v.last = last;
    if (book->pages[first].state == PAGE_BROKEN) { // alone, then
        draw_page(list, book, first, 0, 0, v.window_w, v.window_h);
        v.ending = false;
        v.placed = true;
        return;
    }

    // Two pages get the same height.
    const Page *a = &book->pages[first], *b = &book->pages[last];
    float h = (float)(a->height > b->height ? a->height : b->height);
    float a_w = (float)a->width * h / (float)a->height;
    float b_w = first < last ? (float)b->width * h / (float)b->height : 0;
    float w = a_w + b_w;
    v.fit = v.window_w / w;
    if (h > w * STRIP_SHAPE)
        v.fit = fminf(v.fit, STRIP_WIDTH * v.s / w);
    else
        v.fit = fminf(v.fit, v.window_h / h);
    v.scale = v.fit * v.zoom;
    v.limit_x = fmaxf(w - v.window_w / v.scale, 0);
    v.min_y = 0;
    v.max_y = fmaxf(h - v.window_h / v.scale, 0);
    if (!v.placed) {
        v.x = start_x();
        v.y = v.target_y = v.ending ? v.max_y : v.start * h;
        v.placed = true;
        v.ending = false;
    }
    move(dt);

    a_w = roundf(a_w * v.scale);
    b_w = roundf(b_w * v.scale);
    h = roundf(h * v.scale);
    v.left = v.limit_x > 0 ? roundf(-v.x * v.scale) : roundf((v.window_w - a_w - b_w) / 2);
    v.top = v.max_y > 0 ? roundf(-v.y * v.scale) : roundf((v.window_h - h) / 2);
    bool swap = settings_get()->right_to_left;
    draw_page(list, book, first, v.left + (swap ? b_w : 0), v.top, a_w, h);
    if (first < last)
        draw_page(list, book, last, v.left + (swap ? 0 : a_w), v.top, b_w, h);
    prepare(list, book, first, last, before, after);
}

// ---------------------------------------------------------------- Drawing the strip

// Height by width.
static float shape_of(const Book *book, int index)
{
    const Page *page = &book->pages[index];
    return page->width > 0 ? (float)page->height / (float)page->width : v.shape;
}

// Makes another page the one that y counts from.
static void count_from(const Book *book, int page)
{
    float moved = 0;
    for (; v.page < page; v.page++)
        moved -= shape_of(book, v.page);
    for (; v.page > page; v.page--)
        moved += shape_of(book, v.page - 1);
    v.y += moved;
    v.target_y += moved;
    v.min_y += moved;
    v.max_y += moved;
}

static void draw_strip(DrawList *list, Book *book, float dt)
{
    int count = book->page_count;
    v.fit = fminf(v.window_w, STRIP_WIDTH * v.s);
    v.scale = v.fit * v.zoom;
    v.limit_x = fmaxf(1 - v.window_w / v.scale, 0);
    float window = v.window_h / v.scale;

    if (!v.placed && v.ending) {
        v.page = count - 1;
        v.top_shape = 0;
    }
    // A page that has just loaded may be higher or lower than expected. Stay at
    // the same place in it.
    float shape = shape_of(book, v.page);
    if (v.top_shape > 0 && v.y > 0 && shape != v.top_shape) {
        float moved = v.y * (shape / v.top_shape - 1);
        v.y += moved;
        v.target_y += moved;
    }
    v.min_y = v.max_y = 0;
    for (int i = 0; i < count; i++)
        *(i < v.page ? &v.min_y : &v.max_y) += shape_of(book, i) * (i < v.page ? -1.0f : 1.0f);
    v.max_y = fmaxf(v.max_y - window, v.min_y);
    if (!v.placed) {
        v.x = start_x();
        v.y = v.target_y = v.ending ? v.max_y : fminf(v.start * shape, v.max_y);
        v.placed = !v.ending; // see below
    }
    move(dt);

    int top = v.page;
    float edge = 0;
    while (top > 0 && v.y < edge)
        edge -= shape_of(book, --top);
    while (top < count - 1 && v.y >= edge + shape_of(book, top))
        edge += shape_of(book, top++);
    count_from(book, top);
    v.top_shape = shape_of(book, v.page);

    // Load what is visible, three screens ahead and two back.
    int last = v.page, before = 0, after = 0;
    float bottom = shape_of(book, last) - v.y;
    while (last < count - 1 && bottom < window)
        bottom += shape_of(book, ++last);
    for (float end = bottom; last + after < count - 1 && end < 4 * window;)
        end += shape_of(book, last + ++after);
    for (float start = -v.y; v.page - before > 0 && start > -2 * window;)
        start -= shape_of(book, v.page - ++before);
    // Pages many screens high take long to load, so start on the closest ones earlier.
    // Not always, because there may be no memory for three of them.
    if (!after && last < count - 1 && bottom < 9 * window)
        after = 1;
    if (!before && v.page > 0 && v.y < 4 * window)
        before = 1;
    v.first = v.page;
    v.last = last;
    book_want(v.page, last, before, after);

    float w = roundf(v.scale);
    v.left = v.limit_x > 0 ? roundf(-v.x * v.scale) : roundf((v.window_w - w) / 2);
    v.top = roundf(-v.y * v.scale);
    float position = -v.y, y = v.top;
    bool ready = true;
    for (int i = v.page; i <= last; i++) {
        position += shape_of(book, i);
        float next = roundf(position * v.scale);
        draw_page(list, book, i, v.left, y, w, next - y);
        y = next;
        ready = ready && settled(&book->pages[i]);
        if (book->pages[i].state == PAGE_LOADED)
            v.shape = shape_of(book, i); // the best guess for the next pages
    }
    prepare(list, book, v.page, last, before, after);
    // The end only stays where it is once the height of these pages is known.
    if (ready && !v.placed) {
        v.placed = true;
        v.ending = false;
    }
}

// Is there nothing left to scroll to? The target counts, not where we are.
static bool at_edge(float direction)
{
    float edge = direction > 0 ? v.max_y : v.min_y;
    return v.scale <= 0 || fabsf(edge - v.target_y) * v.scale < 1;
}

// The page in the middle of the window.
static int current_page(const Book *book)
{
    if (settings_get()->view != VIEW_STRIP || !v.placed || v.scale <= 0)
        return v.first;
    if (v.max_y > v.min_y && at_edge(1))
        return v.last; // may be too low to ever reach the middle
    int page = v.page;
    float middle = v.y + v.window_h / v.scale / 2;
    for (; page < book->page_count - 1 && middle > shape_of(book, page); page++)
        middle -= shape_of(book, page);
    return page;
}

// ---------------------------------------------------------------- Progress

// Notes where we are. Turning a page is saved at once; scrolling now and then,
// and when leaving.
static void track(const Book *book)
{
    if (v.resume || !v.placed)
        return;
    const Page *page = &book->pages[v.first];
    Progress now = book->chapters[book->reading].progress;
    now.page = v.first;
    now.place = 0;
    if (v.scale > 0 && page->state == PAGE_LOADED) {
        float height = settings_get()->view == VIEW_STRIP ? shape_of(book, v.first)
                                                          : (float)page->height;
        now.place = between(v.y / height, 0, 1);
    }
    bool done = v.last == book->page_count - 1 && settled(&book->pages[v.last]) && at_edge(1);
    if (done && (now.read || !v.jumped)) {
        now.read = true;
        now.page = 0; // next time, from the start
        now.place = 0;
    }
    bool turned = now.page != v.now.page || now.read != v.now.read;
    if (!turned && fabsf(now.place - v.now.place) < 0.001f)
        return;
    now.last_read = store_now();
    v.now = now;
    v.unsaved = true;
    if (turned || plat_now_ns() - v.saved > SAVE_NS)
        save();
}

// ---------------------------------------------------------------- Options

static void change(Settings settings)
{
    Book *book = book_update();
    int page = book->page_count ? current_page(book) : 0;
    settings_set(settings);
    show_page(page, false);
    v.bar = ui_seconds_from_now(1.3f);
}

static void set_view(ReaderView view)
{
    Settings settings = *settings_get();
    if (settings.view == view)
        return;
    settings.view = view;
    v.zoom = 1; // the same zoom could cut off most of the page in another view
    change(settings);
}

static void turn_around(void)
{
    Settings settings = *settings_get();
    settings.right_to_left = !settings.right_to_left;
    change(settings);
}

// Back to the list of chapters, at the one that was being read.
static void leave(void)
{
    save();
    detail_view_select(book_update()->reading);
    app_show_manga(NULL);
}

// ---------------------------------------------------------------- Title bar

// Its right end is at x, which moves to its left end. Returns whether it was clicked.
static bool button(DrawList *list, Icon icon, const char *text, float *x, bool on, float opacity,
                   bool live)
{
    float s = v.s, h = roundf(30 * s), y = roundf((BAR * s - h) / 2), size = roundf(16 * s);
    float icon_w = !icon ? 0 : text[0] ? size + 6 * s : size;
    float w = roundf(text_width(text, 13 * s) + icon_w + 20 * s);
    *x -= w;
    bool hover = ui_hover(*x, 0, w, BAR * s);
    if (on || hover)
        draw_quad(list, (Quad){.x = *x, .y = y, .w = w, .h = h, .radius = theme_radius(8 * s),
                               .color = ui_opacity(theme.text, (on ? 0.16f : 0.08f) * opacity)});
    uint32_t color = ui_opacity(on || hover ? theme.text : theme.text_normal, opacity);
    icon_draw(list, icon, *x + 10 * s, y + (h - size) / 2, size,
              on ? ui_opacity(theme.accent, opacity) : color);
    text_draw(list, text, *x + 10 * s + icon_w, ui_baseline(y, h, 13 * s), 13 * s, color, 0);
    return live && ui_clicked(*x, 0, w, BAR * s);
}

static void keep_bar(float seconds) // at least
{
    uint64_t gone = ui_seconds_from_now(seconds);
    v.bar = gone > v.bar ? gone : v.bar;
}

// How visible the title bar is.
static float update_bar(void)
{
    // While the pointer rests on it there may be no frames, so what counts is that it
    // was there until now.
    bool before = v.on_bar;
    v.on_bar = ui_hover(0, 0, v.window_w, BAR * v.s);
    if (before || v.on_bar)
        keep_bar(0.8f);
    return v.on_bar ? 1 : ui_fade_out(v.bar, FADE);
}

static void show_help(bool show)
{
    v.help = show;
    v.pressed = false; // whatever the button was held for
    v.held = 0;
}

static void draw_title_bar(DrawList *list, const Book *book, float opacity)
{
    float s = v.s, h = BAR * s;
    bool live = v.bar_live; // nobody clicks a button that cannot be seen
    v.bar_live = opacity > 0;
    if (opacity <= 0)
        return;
    Quad bar = {.w = v.window_w, .h = h, .color = ui_opacity(theme.background, 0.94f * opacity)};
    ui_make_glass(&bar, opacity);
    draw_quad(list, bar);

    const Settings settings = *settings_get();
    const char *back = "Back";
    float left = 10 * s + roundf(text_width(back, 13 * s) + roundf(16 * s) + 26 * s);
    float right = v.window_w - 10 * s;
    float x = left;
    bool leaving = button(list, ICON_BACK, back, &x, false, opacity, live);

    static const char *const views[] = {"Single", "Dual", "Strip"}; // by ReaderView
    static const Icon icons[] = {ICON_SINGLE, ICON_DUAL, ICON_STRIP};
    int view = -1;
    for (int i = 2; i >= 0; i--, right -= 2 * s)
        if (button(list, icons[i], views[i], &right, settings.view == (ReaderView)i, opacity, live))
            view = i;
    bool turned = false;
    if (settings.view != VIEW_STRIP) { // which only goes down
        right -= 10 * s;
        turned = button(list, ICON_NONE, settings.right_to_left ? "Right to left" : "Left to right",
                        &right, false, opacity, live);
    }
    right -= 10 * s;
    bool helping = button(list, ICON_HELP, "", &right, v.help, opacity, live);

    float room = right - left - 24 * s, baseline = ui_baseline(0, h, 14 * s);
    const char *chapter = book->chapters[book->reading].title;
    if (room > 40 * s) {
        float chapter_w = fminf(heading_width(chapter, 14 * s), room);
        heading_draw(list, chapter, left + 12 * s, baseline, 14 * s, ui_opacity(theme.text, opacity),
                     room);
        room -= chapter_w + 14 * s;
        // The manga, then who made it available.
        char about[400] = "";
        const Offer *offer = book->chapters[book->reading].offer;
        const char *manga = library_name(book->title);
        if (strcmp(chapter, manga) != 0)
            snprintf(about, sizeof about, "%.200s", manga);
        if (offer) {
            size_t used = strlen(about);
            snprintf(about + used, sizeof about - used, "%s%s%s%.120s", used ? "  \xC2\xB7  " : "",
                     book->stored.sources[offer->source].site, offer->team[0] ? ", " : "",
                     offer->team);
        }
        if (room > 60 * s)
            text_draw(list, about, left + chapter_w + 26 * s, baseline, 14 * s,
                      ui_opacity(theme.text_dim, opacity), room);
    }

    // Last, because these change what was used above.
    if (leaving)
        leave();
    else if (view >= 0)
        set_view((ReaderView)view);
    else if (turned)
        turn_around();
    else if (helping)
        show_help(true);
    if (view >= 0 || turned || helping)
        plat_request_redraw();
}

static void draw_note(DrawList *list, const Book *book, float bar)
{
    float s = v.s, note = ui_fade_out(v.note, FADE), opacity = fmaxf(note, bar);
    if (note <= 0)
        v.message = NULL;
    if (opacity <= 0 || book->page_count == 0)
        return;
    char number[48];
    int page = current_page(book);
    if (settings_get()->view == VIEW_DUAL && v.first < v.last)
        snprintf(number, sizeof number, "%d-%d / %d", page + 1, v.last + 1, book->page_count);
    else
        snprintf(number, sizeof number, "%d / %d", page + 1, book->page_count);
    const char *text = v.message ? v.message : number;
    float w = text_width(text, 13 * s) + 24 * s, h = 28 * s;
    float x = roundf((v.window_w - w) / 2), y = v.window_h - h - 16 * s;
    Quad pill = {.x = x, .y = y, .w = w, .h = h, .radius = h / 2,
                 .color = ui_opacity(theme.background, 0.92f * opacity)};
    ui_make_glass(&pill, opacity);
    draw_quad(list, pill);
    text_draw(list, text, x + 12 * s, ui_baseline(y, h, 13 * s), 13 * s,
              ui_opacity(theme.text, opacity), 0);
}

// While an arrow key is held, the target stays one step ahead of where we are, which
// gives an even speed. It is the one that a single press starts with.
static void keep_scrolling(float dt)
{
    if (!v.held || !v.placed || at_edge((float)v.held))
        return;
    float amount = STEP * v.s * SMOOTH_SPEED * dt * (float)v.held;
    v.target_y = between(v.target_y + amount / v.scale, v.min_y, v.max_y);
    v.last_move = plat_now_ns();
    ui.moving = true;
}

void reader_view_draw(DrawList *list, float dt)
{
    list->background = theme.reader_background;
    Book *book = book_update();
    if (book->reading < 0) {
        app_show_manga(NULL);
        return;
    }
    v.s = list->scale;
    v.window_w = (float)list->width;
    v.window_h = (float)list->height;

    if (book->pages_listed && book->page_count == 0) {
        bool archive = book->chapters[book->reading].archive;
        ui_centered(list, archive ? "No pages could be read from this file"
                                  : "This chapter has no pages",
                    v.window_h / 2, 18 * v.s, theme.text_normal);
        if (archive) // it may be RAR or 7z with the wrong name
            ui_centered(list, "It has to be a ZIP file, often called CBZ, with pictures inside",
                        v.window_h / 2 + 28 * v.s, 14 * v.s, theme.text_dim);
    } else if (book->pages_listed) {
        if (v.resume) {
            const Progress *progress = &book->chapters[book->reading].progress;
            show_page(progress->page, false);
            v.start = progress->place;
            v.resume = false;
        }
        if (v.page >= book->page_count)
            v.page = book->page_count - 1;
        if (settings_get()->view == VIEW_STRIP)
            draw_strip(list, book, dt);
        else
            draw_sheet(list, book, dt);
        keep_scrolling(dt); // from the next frame on
        track(book);
    }
    bool help = v.help, clicked = ui.clicked, has_pointer = ui.has_pointer;
    if (help) // nothing below the list is under the pointer
        ui.clicked = ui.has_pointer = false;
    float bar = update_bar();
    draw_note(list, book, bar);
    draw_title_bar(list, book, bar); // may lead to another screen
    if (help) {
        shortcuts_draw(list);
        ui.has_pointer = has_pointer;
        if (clicked) {
            show_help(false);
            plat_request_redraw();
        }
    }
}

// ---------------------------------------------------------------- Moving around

static void turn_chapter(int step)
{
    Book *book = book_update();
    if (step > 0) { // past the end, so this one is done
        v.jumped = false;
        if (book->page_count)
            track(book);
    }
    int chapter = book->reading + step;
    while (chapter >= 0 && chapter < book->chapter_count && book->chapters[chapter].path &&
           book->chapters[chapter].pages == 0)
        chapter += step;
    bool end = chapter < 0 || chapter >= book->chapter_count;
    if (end || !book->chapters[chapter].path) { // never skips a chapter that is missing
        v.message = !end       ? step > 0 ? "The next chapter is not downloaded"
                                          : "The chapter before is not downloaded"
                    : step > 0 ? "This was the last page"
                               : "This is the first page";
        v.note = ui_seconds_from_now(1.7f);
        return;
    }
    open_chapter(chapter);
    show_page(step > 0 ? 0 : INT_MAX, step < 0);
    v.jumped = step < 0;
    v.bar = ui_seconds_from_now(1.7f); // shows the name of the chapter
}

// In a strip, to the top of the next page, or of this one or the one before.
static void turn_in_strip(const Book *book, int step)
{
    if (v.scale <= 0)
        return; // not drawn yet
    if (at_edge((float)step)) {
        turn_chapter(step);
        return;
    }
    float near = 1 / v.scale, top = 0;
    int page = v.page;
    while (page < book->page_count - 1 && top <= v.target_y + near)
        top += shape_of(book, page++);
    if (step > 0 && top <= v.target_y + near)
        top = v.max_y; // the last page: to its end
    while (step < 0 && page > 0 && top >= v.target_y - near)
        top -= shape_of(book, --page);
    v.target_y = between(top, v.min_y, v.max_y);
    v.jumped = v.jumped && step < 0;
    v.placed = true;
    v.ending = false;
    v.note = ui_seconds_from_now(1.3f);
    v.message = NULL;
}

static void turn(int step) // +1 or -1
{
    Book *book = book_update();
    if (!book->pages_listed || v.resume)
        return;
    int count = book->page_count;
    if (settings_get()->view == VIEW_STRIP && count > 0) {
        turn_in_strip(book, step);
        return;
    }
    int from = step > 0 ? v.last : v.first;
    int page = (from < count ? from : count - 1) + step;
    if (page >= 0 && page < count) {
        show_page(page, step < 0);
        v.jumped = v.jumped && step < 0;
    } else {
        turn_chapter(step);
    }
}

// Down for positive amounts, in screen pixels. Turns the page at the edge.
static void scroll(float amount)
{
    uint64_t now = plat_now_ns();
    v.gliding = false;
    if (!at_edge(amount)) {
        v.target_y = between(v.target_y + amount / v.scale, v.min_y, v.max_y);
        v.placed = true;
        v.ending = false;
        v.last_move = now;
        v.jumped = v.jumped && amount < 0;
    } else if (now - v.last_move > EDGE_PAUSE_NS) {
        turn(amount > 0 ? 1 : -1);
    } else {
        v.last_move = now; // still the movement that got us here
    }
}

// The same for a finger, in logical units.
static void scroll_smoothly(float amount)
{
    if (v.turned)
        return; // the rest of the gesture that turned the page
    if (!at_edge(amount)) {
        scroll(amount * v.s);
        v.y = v.target_y;
        v.push = 0;
        return;
    }
    if (v.pinched)
        return;
    v.push += amount;
    if (fabsf(v.push) >= PUSH) {
        v.push = 0;
        v.turned = true;
        turn(amount > 0 ? 1 : -1);
    }
}

// There is no telling when a finger is put on a touchpad.
static void on_touchpad(float amount)
{
    uint64_t now = plat_now_ns();
    if (now - v.last_push > FINGER_PAUSE_NS) {
        v.push = 0;
        v.turned = v.pinched = false;
    }
    v.last_push = now;
    scroll_smoothly(amount);
}

// Turns the page if the finger has gone far enough to the side, or fast enough.
static void swipe(float side, float up_or_down, float least)
{
    if (v.turned || v.pinched || v.limit_x > 0 || settings_get()->view == VIEW_STRIP ||
        fabsf(side) < least || fabsf(side) < 1.5f * fabsf(up_or_down))
        return;
    v.turned = true;
    turn((side > 0) != settings_get()->right_to_left ? 1 : -1);
}

static void on_touch(const Event *event)
{
    if (event->type == EVENT_TOUCH) {
        ui.ignore_tap = v.gliding && fabsf(v.target_y - v.y) * v.scale > v.s;
        if (v.gliding)
            v.target_y = v.y;
        v.gliding = v.turned = v.pinched = false;
        v.push = v.swiped = v.drifted = 0;
        v.held = 0;
    } else if (event->type == EVENT_SCROLL) {
        v.swiped += event->side;
        v.drifted += event->amount;
        if (v.scale > 0)
            v.x = between(v.x + event->side * v.s / v.scale, 0, v.limit_x);
        swipe(v.swiped, v.drifted, SWIPE);
        // To the side is not a try to scroll past the edge.
        if (v.limit_x > 0 || fabsf(v.drifted) > fabsf(v.swiped) || !at_edge(event->amount))
            scroll_smoothly(event->amount);
    } else if (event->type == EVENT_FLING) {
        swipe(event->side, event->amount, SWIPE_SPEED);
        if (!v.turned && v.placed && v.scale > 0 && event->amount != 0) {
            v.target_y = between(v.y + event->amount / GLIDE * v.s / v.scale, v.min_y, v.max_y);
            v.gliding = true;
            v.jumped = v.jumped && event->amount < 0;
            v.last_move = plat_now_ns();
        }
    }
}

// Moves the point of the sheet that is at from_x, from_y on screen to x, y.
static void zoom_to(float factor, float from_x, float from_y, float x, float y)
{
    if (v.scale <= 0)
        return;
    float sheet_x = (from_x - v.left) / v.scale, sheet_y = (from_y - v.top) / v.scale;
    float least = settings_get()->view == VIEW_STRIP ? MIN_STRIP_ZOOM : 1;
    v.zoom = factor > 0 ? between(v.zoom * factor, least, MAX_ZOOM) : 1;
    v.scale = v.fit * v.zoom;
    v.x = sheet_x - x / v.scale; // cut down to the limits when drawing
    v.y = v.target_y = sheet_y - y / v.scale;
    v.left = x - sheet_x * v.scale; // there may be more before the next frame
    v.top = y - sheet_y * v.scale;
}

static void zoom(float factor, float x, float y) // and that point stays where it is
{
    zoom_to(factor, x, y, x, y);
}

// By two fingers.
static void pinch(const Event *event)
{
    if (event->touch)
        v.pinched = true;
    v.gliding = false;
    v.held = 0;
    if (event->zoom > 0)
        zoom_to(event->zoom, event->x + event->side * v.s, event->y + event->amount * v.s,
                event->x, event->y);
}

static void scroll_step(int direction)
{
    bool smooth = settings_get()->smooth_scrolling;
    if (smooth && v.held == direction)
        return; // see keep_scrolling
    v.held = smooth && !at_edge((float)direction) ? direction : 0;
    scroll(STEP * v.s * (float)direction);
}

static void on_key(Key key)
{
    float screen = v.window_h * 0.85f;
    // In a strip, right is always onward.
    bool turned = settings_get()->right_to_left && settings_get()->view != VIEW_STRIP;
    switch (key) {
    case KEY_RIGHT:
        turn(turned ? -1 : 1);
        break;
    case KEY_LEFT:
        turn(turned ? 1 : -1);
        break;
    case KEY_DOWN:
        scroll_step(1);
        break;
    case KEY_UP:
        scroll_step(-1);
        break;
    case KEY_PAGE_DOWN:
        scroll(screen);
        break;
    case KEY_PAGE_UP:
        scroll(-screen);
        break;
    case KEY_HOME:
        v.resume = false;
        show_page(0, false);
        break;
    case KEY_END:
        v.resume = false;
        show_page(INT_MAX, true);
        v.jumped = true;
        break;
    case KEY_ZOOM_IN:
        zoom(1.25f, v.window_w / 2, v.window_h / 2);
        break;
    case KEY_ZOOM_OUT:
        zoom(0.8f, v.window_w / 2, v.window_h / 2);
        break;
    case KEY_ZOOM_RESET:
        zoom(0, v.window_w / 2, v.window_h / 2);
        break;
    case KEY_1:
        set_view(VIEW_SINGLE);
        break;
    case KEY_2:
        set_view(VIEW_DUAL);
        break;
    case KEY_3:
        set_view(VIEW_STRIP);
        break;
    case KEY_D:
        if (settings_get()->view != VIEW_STRIP)
            turn_around();
        break;
    case KEY_S: // for when the wrong two pages are together
        if (settings_get()->view == VIEW_DUAL && v.first < v.last)
            show_page(v.first + 1, false);
        break;
    case KEY_BACK:
        leave();
        break;
    default:
        break;
    }
}

static void drag(float x, float y)
{
    if (hypotf(x - v.press_x, y - v.press_y) > DRAG_START * v.s)
        v.dragged = true;
    if (v.dragged && v.scale > 0) {
        v.x = between(v.x - (x - v.drag_x) / v.scale, 0, v.limit_x);
        v.y = v.target_y = between(v.y - (y - v.drag_y) / v.scale, v.min_y, v.max_y);
        v.placed = true;
        v.ending = false;
    }
    v.drag_x = x;
    v.drag_y = y;
}

// As usual on touch screens: the sides turn the page, and the middle shows and hides the
// title bar, because there is no pointer to do that.
static void on_tap(float x, float y)
{
    int side = y < BAR * v.s ? 0 : x < v.window_w / 3 ? -1 : x > v.window_w * 2 / 3 ? 1 : 0;
    if (side == 0)
        v.bar = ui_seconds_from_now(v.bar_live ? FADE : 4);
    else if (settings_get()->view == VIEW_STRIP)
        scroll(v.window_h * 0.85f * (float)side);
    else
        turn(settings_get()->right_to_left ? -side : side);
}

static void on_click(float x)
{
    if (settings_get()->view == VIEW_STRIP) {
        scroll(v.window_h * (x < v.window_w / 3 ? -0.85f : 0.85f));
        return;
    }
    // The third on the side where reading starts goes back.
    bool back = settings_get()->right_to_left ? x > v.window_w * 2 / 3 : x < v.window_w / 3;
    turn(back ? -1 : 1);
}

void reader_view_event(const Event *event)
{
    if (event->type == EVENT_KEY && event->key == KEY_HELP) {
        show_help(!v.help);
        return;
    }
    if (v.help) { // a click closes it when drawing
        if (event->type == EVENT_KEY && event->key == KEY_BACK)
            show_help(false);
        return;
    }
    switch (event->type) {
    case EVENT_POINTER:
        if (v.pressed)
            drag(event->x, event->y);
        else
            keep_bar(1.3f);
        break;
    case EVENT_TOUCH:
    case EVENT_FLING:
        on_touch(event);
        break;
    case EVENT_CLICK:
        // Clicks on the title bar are dealt with when drawing it.
        v.pressed = event->y >= BAR * v.s || !v.bar_live;
        v.dragged = false;
        v.press_x = v.drag_x = event->x;
        v.press_y = v.drag_y = event->y;
        break;
    case EVENT_RELEASE:
        if (v.pressed && !v.dragged)
            event->touch ? on_tap(v.press_x, v.press_y) : on_click(v.press_x);
        v.pressed = false;
        break;
    case EVENT_SCROLL:
        if (event->touch)
            on_touch(event);
        else if (event->control)
            zoom(powf(1.2f, -event->amount / 120), ui.pointer_x, ui.pointer_y);
        else if (event->smooth)
            on_touchpad(event->amount);
        else
            scroll(event->amount * v.s);
        break;
    case EVENT_ZOOM:
        pinch(event);
        break;
    case EVENT_KEY:
        on_key(event->key);
        break;
    case EVENT_KEY_RELEASE:
        if (event->key == (v.held > 0 ? KEY_DOWN : KEY_UP) || event->key == KEY_NONE)
            v.held = 0;
        break;
    default:
        break;
    }
}
