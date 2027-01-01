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
#include <stdlib.h>
#include <string.h>

// Logical units.
#define EDGE 12.0f        // around the panels with the buttons
#define PANEL 46.0f       // their height
#define LIFT 10.0f        // how high they float: a large shadow would darken the page
#define BUTTON 38.0f      // both ways
#define SEEK_WIDTH 640.0f // of the panel at the bottom, at most
#define TIP_NS 350000000u // that the pointer rests on a button before it says what it does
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
#define PATIENCE_NS 300000000u // without the pages before it says what it waits for
#define FADE 0.67f // seconds that the panels and the page number take to go away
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

    uint64_t bar, note;  // when the panels with the buttons and the page number are gone
    bool bar_live;       // the panels were visible in the last frame, for clicks
    bool on_bar;         // the pointer was on one, which keeps them there
    bool pointing;       // it has moved since the last key. Otherwise it just lies there
    const char *message; // shown instead of the page number
    bool help;           // the list of shortcuts is open, and gets all keys and clicks
    bool choosing;       // the list of chapters is, which is a menu

    bool seeking;    // the knob at the bottom is held
    bool may_seek;   // a finger is on it that has yet to move
    float seek;      // where it was dragged to, 0 to 1
    float knob;      // where it is drawn; below 0: nowhere yet
    uint64_t waiting; // since when for a website to say what the pages are, 0: it does not
    bool damaged;     // the user has been told that the copy on disk is
    bool retry;       // the button for that was clicked

    int tip;         // the button that the pointer is on
    uint64_t tip_at; // when it says what it does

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
    Quad panels[4];              // those with the buttons; the last one is a note with one
    Quad retries[4];             // the buttons in the place of pages
    int retry_count;
    Quad track;                  // for the knob
    bool mirrored;               // it goes from right to left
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
    v.knob = -1;
    v.seeking = v.damaged = false;
    v.waiting = 0;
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

static bool on_panel(float x, float y);

// What to do about a page, or a chapter, that did not come. `y` is the top.
static void draw_retry(DrawList *list, float middle, float y)
{
    const char *text = "Try again";
    if (v.retry_count == sizeof v.retries / sizeof *v.retries)
        return;
    Quad box = {.w = ui_button_width(ICON_NONE, text, v.s), .h = roundf(MENU_BUTTON * v.s)};
    box.x = roundf(middle - box.w / 2);
    box.y = roundf(y);
    v.retries[v.retry_count++] = box;
    bool clicked = ui_button(list, ICON_NONE, text, box.x, box.y);
    if (clicked && !v.help && !v.choosing && !on_panel(ui.pointer_x, ui.pointer_y))
        v.retry = true;
}

static void draw_middle(DrawList *list, const char *text, float middle, float y, float size,
                        uint32_t color, float room)
{
    float w = fminf(text_width(text, size), room);
    text_draw(list, text, middle - w / 2, y, size, color, room + 1);
}

// Fills the box with the page, or with something in its place. The box must be
// in whole pixels, so that neighbours meet without a seam.
static void draw_page(DrawList *list, Book *book, int index, float x, float y, float w, float h)
{
    Page *page = &book->pages[index];
    float s = v.s, middle = y + h / 2;
    if (page->state == PAGE_BROKEN) {
        float center = x + w / 2, room = w - 24 * s;
        draw_middle(list, page->online ? "This page could not be loaded" : "This page cannot be shown",
                    center, middle - 8 * s, 18 * s, theme.text_normal, room);
        draw_middle(list, page->online && page->error ? page->error : page->name, center,
                    middle + 18 * s, 13 * s, theme.text_dim, room);
        if (page->online)
            draw_retry(list, center, middle + 38 * s);
    } else if (page->state != PAGE_LOADED) {
        char number[16];
        snprintf(number, sizeof number, "%d", index + 1);
        text_draw(list, number, x + (w - text_width(number, 56 * s)) / 2, middle + 20 * s, 56 * s,
                  theme.text_faint, 0);
        if (page->online && page->state == PAGE_UNLOADED)
            draw_middle(list, "Loading", x + w / 2, middle + 48 * s, 13 * s, theme.text_dim, w);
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
    if (v.resume || !v.placed || v.seeking)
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
    const Page *last = &book->pages[v.last];
    bool seen = settled(last) && !(last->state == PAGE_BROKEN && last->online); // not just late
    bool done = v.last == book->page_count - 1 && seen && at_edge(1);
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

// ---------------------------------------------------------------- Other chapters

static void say(const char *message)
{
    v.message = message;
    v.note = ui_seconds_from_now(1.7f);
}

// The next chapter with pages, or the one before. It may be one that cannot be read, because it
// is only on some website, or past the last.
static int chapter_after(const Book *book, int step)
{
    int chapter = book->reading + step;
    while (chapter >= 0 && chapter < book->chapter_count && book->chapters[chapter].path &&
           !book_can_read(book, chapter))
        chapter += step;
    return chapter;
}

// Goes on where the user left off in that chapter.
static void choose_chapter(const Book *book, int chapter)
{
    if (chapter < 0 || chapter >= book->chapter_count || chapter == book->reading)
        return;
    if (!book_can_read(book, chapter)) {
        say(book->chapters[chapter].path ? "This chapter has no pages"
                                         : "This chapter is not downloaded");
        return;
    }
    open_chapter(chapter);
    show_page(0, false);
    v.resume = true;
    v.jumped = false;
    v.bar = ui_seconds_from_now(1.7f);
}

// For the buttons. Unlike turning the last page, this also works halfway.
static void jump_chapter(const Book *book, int step)
{
    if (step > 0 && book->page_count) { // as in turn_chapter
        v.jumped = false;
        track(book);
    }
    choose_chapter(book, chapter_after(book, step));
}

// ---------------------------------------------------------------- Going to a page

// How far we are, 0 to 1.
static float position(const Book *book)
{
    if (v.seeking)
        return v.seek;
    if (settings_get()->view == VIEW_STRIP && v.placed && v.max_y > v.min_y)
        return between((v.y - v.min_y) / (v.max_y - v.min_y), 0, 1);
    return v.last >= book->page_count - 1 ? 1 : (float)v.first / (float)(book->page_count - 1);
}

// The page that is there.
static int page_at(const Book *book, float position)
{
    int count = book->page_count;
    if (settings_get()->view != VIEW_STRIP || v.scale <= 0 || position >= 1)
        return (int)(position * (float)(count - 1) + 0.5f);
    float y = v.min_y + position * (v.max_y - v.min_y) + v.window_h / v.scale / 2;
    int page = v.page;
    while (page > 0 && y < 0)
        y += shape_of(book, --page);
    while (page < count - 1 && y > shape_of(book, page))
        y -= shape_of(book, page++);
    return page;
}

// Where that is on the track, and the other way around.
static float on_track(float position)
{
    return v.track.x + v.track.w * (v.mirrored ? 1 - position : position);
}

static float position_at(float x)
{
    float position = v.track.w > 0 ? between((x - v.track.x) / v.track.w, 0, 1) : 0;
    return v.mirrored ? 1 - position : position;
}

static void seek(float x)
{
    const Book *book = book_update();
    if (book->page_count == 0 || v.resume)
        return;
    v.seeking = true;
    v.seek = position_at(x);
    v.held = 0;
    if (settings_get()->view == VIEW_STRIP) {
        if (v.scale <= 0)
            return; // not drawn yet
        v.y = v.target_y = v.min_y + v.seek * (v.max_y - v.min_y);
        v.gliding = v.ending = false;
        v.placed = v.jumped = true;
        return;
    }
    int page = page_at(book, v.seek);
    if (page >= v.first && page <= v.last)
        return;
    bool dual = settings_get()->view == VIEW_DUAL, last = page == book->page_count - 1;
    if (dual && !last && page > 0 && (page - v.first) % 2 != 0)
        page--; // so that the same pages stay together
    show_page(page, dual && last);
    v.jumped = true;
}

// ---------------------------------------------------------------- Panels with buttons

// What was clicked. Done after drawing, because it changes what is drawn.
typedef enum {
    DO_NOTHING,
    DO_LEAVE,
    DO_CHOOSE,
    DO_TURN_AROUND,
    DO_VIEW, // and the two after it, by ReaderView
    DO_HELP = DO_VIEW + 3,
    DO_GO_BACK,
    DO_GO_ON,
} Action;

// Says what a button does, or which page it is, above or below it.
typedef struct {
    int of; // the button, 0 if there is nothing to say
    bool above, now;
    const char *key;
    char text[200];
    float x, y; // of the middle of that side
} Tip;

static bool inside(Quad box, float x, float y)
{
    return x >= box.x && x < box.x + box.w && y >= box.y && y < box.y + box.h;
}

// Is this on one of the panels, or so close that it must have been meant for that?
static bool on_panel(float x, float y)
{
    for (int i = 0; i < 4; i++) {
        Quad box = v.panels[i];
        float near = 5 * v.s;
        if (box.w > 0 && inside((Quad){.x = box.x - near, .y = box.y - near, .w = box.w + 2 * near,
                                       .h = box.h + 2 * near}, x, y))
            return v.bar_live;
    }
    return false;
}

static void keep_bar(float seconds) // at least
{
    uint64_t gone = ui_seconds_from_now(seconds);
    v.bar = gone > v.bar ? gone : v.bar;
}

// How visible the panels are.
static float update_bar(void)
{
    // While the pointer rests on one there may be no frames, so what counts is that it
    // was there until now.
    bool before = v.on_bar;
    v.on_bar = v.seeking || v.choosing ||
               (v.pointing && ui.has_pointer && !ui.tapped &&
                (ui.pointer_y < (EDGE + PANEL) * v.s || on_panel(ui.pointer_x, ui.pointer_y)));
    if (before || v.on_bar)
        keep_bar(0.8f);
    return v.on_bar ? 1 : ui_fade_out(v.bar, FADE);
}

static void show_help(bool show)
{
    v.help = show;
    v.pressed = v.seeking = v.may_seek = false; // whatever the button was held for
    v.held = 0;
}

// For what matters less. Not that much less on glass, as there may be a white page behind it.
static uint32_t less(float opacity)
{
    return ui_opacity(theme.glass ? theme.text_normal : theme.text_dim, opacity);
}

static void draw_panel(DrawList *list, int index, float x, float y, float w, float opacity)
{
    float h = roundf(PANEL * v.s);
    v.panels[index] = (Quad){.x = x, .y = y, .w = w, .h = h};
    ui_panel_above(list, x, y, w, h, theme_radius(13 * v.s), LIFT, opacity);
}

// What is lit up behind a button.
static void draw_light(DrawList *list, Quad box, float light, float opacity)
{
    box.radius = theme_radius(9 * v.s);
    box.color = ui_opacity(theme.text, light * opacity);
    draw_quad(list, box);
}

// A square one. Returns whether it was clicked, which `tip` is for if the pointer is there.
static bool button(DrawList *list, Action action, Icon icon, float x, float y, bool on, bool works,
                   float opacity, Tip *tip)
{
    float w = roundf(BUTTON * v.s), size = roundf(18 * v.s);
    Quad box = {.x = x, .y = y, .w = w, .h = w};
    bool hover = ui_hover(x, y, w, w);
    if (on || (hover && works))
        draw_light(list, box, on ? 0.15f : 0.08f, opacity);
    uint32_t color = on                ? theme.accent
                     : !works          ? theme.text_faint
                     : hover           ? theme.text
                                       : theme.text_normal;
    icon_draw(list, icon, x + roundf((w - size) / 2), y + roundf((w - size) / 2), size,
              ui_opacity(color, opacity));
    if (hover)
        *tip = (Tip){.of = (int)action, .x = x + w / 2, .key = ""};
    return v.bar_live && ui_clicked(x, y, w, w); // nobody clicks what cannot be seen
}

static void name_tip(Tip *tip, Action action, const char *text, const char *key)
{
    if (tip->of != (int)action)
        return;
    snprintf(tip->text, sizeof tip->text, "%s", text);
    tip->key = key;
}

// The manga, then who made the chapter available.
static void describe(const Book *book, char *about, size_t size)
{
    const Chapter *chapter = &book->chapters[book->reading];
    const char *manga = library_name(book->title);
    about[0] = '\0';
    if (strcmp(chapter->title, manga) != 0)
        snprintf(about, size, "%.200s", manga);
    const Offer *offer = book->online ? book->online : chapter->offer;
    if (offer) {
        size_t used = strlen(about);
        snprintf(about + used, size - used, "%s%s%s%.120s", used ? "  \xC2\xB7  " : "",
                 book->stored.sources[offer->source].site, offer->team[0] ? ", " : "",
                 offer->team);
    }
}

// At the top: where we are on the left, and how it looks on the right.
static Action draw_top(DrawList *list, const Book *book, float opacity, Tip *tip)
{
    Action action = DO_NOTHING;
    const Settings *settings = settings_get();
    float s = v.s, edge = roundf(EDGE * s), pad = roundf((PANEL - BUTTON) / 2 * s);
    float size = roundf(BUTTON * s), gap = roundf(2 * s), part = roundf(8 * s);
    float top = roundf((EDGE - 8 * (1 - opacity)) * s), y = top + pad; // slides in
    bool turns = settings->view != VIEW_STRIP; // which only goes down
    bool helps = v.window_w > 480 * s;         // or the name of the chapter needs the room

    float w = 2 * pad + 3 * size + 2 * gap + (turns ? size + part : 0) + (helps ? size + part : 0);
    float x = v.window_w - edge - w, right = x;
    draw_panel(list, 1, x, top, w, opacity);
    x += pad;
    if (turns) {
        bool mirrored = settings->right_to_left;
        if (button(list, DO_TURN_AROUND, mirrored ? ICON_LEFTWARD : ICON_RIGHTWARD, x, y, false,
                   true, opacity, tip))
            action = DO_TURN_AROUND;
        name_tip(tip, DO_TURN_AROUND, mirrored ? "Right to left" : "Left to right", "D");
        x += size + part;
    }
    static const struct {
        Icon icon;
        const char *name, *key;
    } views[] = {{ICON_SINGLE, "Single page", "1"}, // by ReaderView
                 {ICON_DUAL, "Two pages", "2"},
                 {ICON_STRIP, "Strip", "3"}};
    for (int i = 0; i < 3; i++) {
        if (button(list, (Action)(DO_VIEW + i), views[i].icon, x, y, settings->view == (ReaderView)i,
                   true, opacity, tip))
            action = (Action)(DO_VIEW + i);
        name_tip(tip, (Action)(DO_VIEW + i), views[i].name, views[i].key);
        x += size + gap;
    }
    x += part - gap;
    if (helps && button(list, DO_HELP, ICON_HELP, x, y, false, true, opacity, tip))
        action = DO_HELP;
    name_tip(tip, DO_HELP, "Shortcuts", "?");

    // As wide as the names, if there is room for that.
    char about[400];
    const char *chapter = book->chapters[book->reading].title;
    describe(book, about, sizeof about);
    bool others = book->chapter_count > 1;
    float arrow = others ? roundf(16 * s) + 8 * s : 0;
    float room = right - roundf(8 * s) - edge - 2 * pad - size - gap - 20 * s - arrow;
    float names = fminf(ceilf(fmaxf(heading_width(chapter, 14 * s), text_width(about, 12 * s))) + 1,
                        room);
    bool named = names > 24 * s;
    float name_w = roundf(names + 20 * s + arrow);
    draw_panel(list, 0, edge, top, 2 * pad + size + (named ? gap + name_w : 0), opacity);
    x = edge + pad;
    if (button(list, DO_LEAVE, ICON_BACK, x, y, false, true, opacity, tip))
        action = DO_LEAVE;
    name_tip(tip, DO_LEAVE, "Back to the chapters", "Esc");
    tip->y = top + roundf(PANEL * s);
    if (!named)
        return action;
    x += size + gap;
    if (others && (ui_hover(x, y, name_w, size) || v.choosing))
        draw_light(list, (Quad){.x = x, .y = y, .w = name_w, .h = size}, 0.08f, opacity);
    if (others && v.bar_live && ui_clicked(x, y, name_w, size))
        action = DO_CHOOSE;
    float line = about[0] ? y + 16 * s : ui_baseline(y, size, 14 * s);
    heading_draw(list, chapter, x + 10 * s, line, 14 * s, ui_opacity(theme.text, opacity), names);
    text_draw(list, about, x + 10 * s, y + 31.5f * s, 12 * s, less(opacity), names);
    if (others)
        icon_draw(list, ICON_OPEN, x + name_w - roundf(16 * s) - 8 * s,
                  y + roundf((size - 16 * s) / 2), roundf(16 * s),
                  ui_opacity(theme.text_normal, opacity));
    return action;
}

static void name_chapter(const Book *book, Tip *tip, Action action, int step)
{
    int chapter = chapter_after(book, step);
    bool end = chapter < 0 || chapter >= book->chapter_count;
    char text[sizeof tip->text];
    snprintf(text, sizeof text, "%.150s%s",
             end ? step > 0 ? "This is the last chapter" : "This is the first chapter"
                 : book->chapters[chapter].title,
             end || book_can_read(book, chapter) ? "" : " is not downloaded");
    name_tip(tip, action, text, "");
}

static bool can_go(const Book *book, int step)
{
    int chapter = chapter_after(book, step);
    return book_can_read(book, chapter);
}

static void page_number(const Book *book, char *text, size_t size)
{
    int page = v.seeking ? page_at(book, v.seek) : current_page(book);
    if (settings_get()->view == VIEW_DUAL && v.first < v.last && !v.seeking)
        snprintf(text, size, "%d-%d", page + 1, v.last + 1);
    else
        snprintf(text, size, "%d", page + 1);
}

// At the bottom: a track to go to any page of the chapter, between the other chapters.
// All of it is mirrored if reading goes to the left.
static Action draw_bottom(DrawList *list, const Book *book, float opacity, float dt, Tip *tip)
{
    Action action = DO_NOTHING;
    float s = v.s, edge = roundf(EDGE * s), pad = roundf((PANEL - BUTTON) / 2 * s);
    float size = roundf(BUTTON * s), h = roundf(PANEL * s);
    float w = roundf(fminf(v.window_w - 2 * edge, SEEK_WIDTH * s));
    float x = roundf((v.window_w - w) / 2);
    float top = roundf(v.window_h - h - (EDGE - 8 * (1 - opacity)) * s), y = top + pad;
    bool dual = settings_get()->view == VIEW_DUAL;
    bool mirrored = settings_get()->right_to_left && settings_get()->view != VIEW_STRIP;
    draw_panel(list, 2, x, top, w, opacity);

    for (int i = 0; i < 2; i++) { // on the left, on the right
        int step = (i == 1) != mirrored ? 1 : -1;
        Action go = step > 0 ? DO_GO_ON : DO_GO_BACK;
        bool works = can_go(book, step);
        int before = tip->of;
        if (button(list, go, i ? ICON_TO_END : ICON_TO_START, i ? x + w - pad - size : x + pad, y,
                   false, works, opacity, tip) && works)
            action = go;
        name_chapter(book, tip, go, step);
        if (tip->of != before) {
            tip->above = true;
            tip->y = top;
        }
    }
    v.track = (Quad){0};
    if (book->page_count == 0)
        return action;

    // Both numbers get as much room as the longest, so that the track stays where it is.
    char number[48], total[24], longest[48];
    page_number(book, number, sizeof number);
    snprintf(total, sizeof total, "%d", book->page_count);
    snprintf(longest, sizeof longest, dual ? "%d-%d" : "%d", book->page_count, book->page_count);
    float slot = ceilf(text_width(longest, 13 * s)) + 2 * s, inner = pad + size + 6 * s;
    const char *left = mirrored ? total : number, *right = mirrored ? number : total;
    float baseline = ui_baseline(top, h, 13 * s);
    uint32_t here = ui_opacity(theme.text, opacity), all = less(opacity);
    text_draw(list, left, x + inner + (slot - text_width(left, 13 * s)) / 2, baseline, 13 * s,
              mirrored ? all : here, 0);
    text_draw(list, right, x + w - inner - slot + (slot - text_width(right, 13 * s)) / 2, baseline,
              13 * s, mirrored ? here : all, 0);

    float ends = inner + slot + 16 * s;
    v.mirrored = mirrored;
    v.track = (Quad){.x = x + ends, .y = top, .w = fmaxf(w - 2 * ends, 1), .h = h};
    float target = position(book), reach = 9 * s;
    bool jumps = v.seeking || v.knob < 0 || !v.bar_live || settings_get()->view == VIEW_STRIP;
    v.knob = jumps ? target : ui_approach(v.knob, target, SPEED, dt, 0.5f / v.track.w);
    bool hover = ui_hover(v.track.x - reach, top, v.track.w + 2 * reach, h);

    float knob = on_track(v.knob), start = on_track(0), thick = fmaxf(roundf(4 * s), 2);
    Quad line = {.x = v.track.x, .y = top + roundf((h - thick) / 2), .w = v.track.w, .h = thick,
                 .radius = thick / 2, .color = ui_opacity(theme.text, 0.18f * opacity)};
    draw_quad(list, line);
    line.x = fminf(start, knob);
    line.w = fmaxf(fabsf(knob - start), thick);
    line.color = ui_opacity(theme.accent, opacity);
    draw_quad(list, line);
    float round = roundf((hover || v.seeking ? 16 : 12) * s);
    draw_quad(list, (Quad){.x = knob - round / 2, .y = top + (h - round) / 2, .w = round, .h = round,
                           .radius = round / 2, .color = ui_opacity(theme.accent, opacity)});

    if (hover || v.seeking) { // which page that would be
        float there = v.seeking ? v.seek : position_at(ui.pointer_x);
        *tip = (Tip){.of = -1, .above = true, .now = true, .key = "", .x = on_track(there), .y = top};
        snprintf(tip->text, sizeof tip->text, "%d", page_at(book, there) + 1);
    }
    return action;
}

static void draw_tip(DrawList *list, const Tip *tip, float opacity)
{
    // A finger covers what it is on, and is gone at once.
    int of = ui.tapped ? 0 : tip->of;
    if (of != v.tip) { // from one button to the next there is no waiting again
        uint64_t now = plat_now_ns();
        bool shown = v.tip && of && now >= v.tip_at;
        v.tip_at = shown ? now : now + TIP_NS;
        v.tip = of;
    }
    if (!of || !tip->text[0] || opacity <= 0)
        return;
    if (!tip->now && plat_now_ns() < v.tip_at) {
        plat_redraw_at(v.tip_at);
        return;
    }
    float s = v.s, size = 13 * s, h = roundf(28 * s), edge = EDGE * s;
    float key = tip->key[0] ? text_width(tip->key, size) + 10 * s : 0;
    float room = v.window_w - 2 * edge - 20 * s - key, names = fminf(text_width(tip->text, size), room);
    float w = roundf(names + key + 20 * s);
    float x = roundf(between(tip->x - w / 2, edge, fmaxf(v.window_w - edge - w, edge)));
    float y = tip->y + roundf(tip->above ? -h - 8 * s : 8 * s);
    float line = fmaxf(floorf(s), 1), radius = theme_radius(8 * s);
    // Never glass: there would be too much of it.
    draw_quad(list, (Quad){.x = x - line, .y = y - line, .w = w + 2 * line, .h = h + 2 * line,
                           .radius = radius + line, .color = ui_opacity(theme.panel_border, opacity)});
    draw_quad(list, (Quad){.x = x, .y = y, .w = w, .h = h, .radius = radius,
                           .color = ui_opacity(theme.panel, opacity)});
    float baseline = ui_baseline(y, h, size);
    text_draw(list, tip->text, x + 10 * s, baseline, size, ui_opacity(theme.text, opacity), room + 1);
    text_draw(list, tip->key, x + w - 10 * s - text_width(tip->key, size), baseline, size,
              ui_opacity(theme.text_dim, opacity), 0);
}

// Something to say, or the page while the panels do not show it.
static void draw_note(DrawList *list, const Book *book, float bar)
{
    float s = v.s, opacity = ui_fade_out(v.note, FADE);
    if (opacity <= 0)
        v.message = NULL;
    if (!v.message)
        opacity *= 1 - bar;
    if (opacity <= 0 || book->page_count == 0)
        return;
    char page[48], number[80];
    page_number(book, page, sizeof page);
    snprintf(number, sizeof number, "%s / %d", page, book->page_count);
    const char *text = v.message ? v.message : number;
    float w = roundf(text_width(text, 13 * s) + 26 * s), h = roundf(30 * s);
    float x = roundf((v.window_w - w) / 2);
    float y = roundf(v.window_h - h - (EDGE + (v.message ? (PANEL + 8) * bar : 0)) * s);
    ui_panel_above(list, x, y, w, h, h / 2, LIFT, opacity);
    text_draw(list, text, x + 13 * s, ui_baseline(y, h, 13 * s), 13 * s,
              ui_opacity(theme.text, opacity), 0);
}

// Why this is not the copy on disk, and a button to replace that. Returns whether it was clicked.
static bool draw_damage(DrawList *list, const Book *book, float bar)
{
    v.panels[3].w = 0;
    if (!book->damaged || !book->online || book->page_count == 0 || v.message || bar <= 0)
        return false;
    float s = v.s, size = 13 * s, h = roundf(36 * s);
    char text[200];
    snprintf(text, sizeof text, "The downloaded copy is damaged. Reading from %.100s",
             book->stored.sources[book->online->source].site);
    const char *action = app_can_download_again() ? "Download again" : "";
    float action_w = action[0] ? roundf(text_width(action, size) + 28 * s) : roundf(14 * s);
    float room = v.window_w - 2 * EDGE * s - 14 * s - action_w;
    float text_w = fminf(ceilf(text_width(text, size)), fmaxf(room, 0));
    float w = roundf(14 * s + text_w + action_w), x = roundf((v.window_w - w) / 2);
    float y = roundf(v.window_h - h - (EDGE + PANEL + 8) * s);
    v.panels[3] = (Quad){.x = x, .y = y, .w = w, .h = h};
    ui_panel_above(list, x, y, w, h, theme_radius(11 * s), LIFT, bar);
    text_draw(list, text, x + 14 * s, ui_baseline(y, h, size), size, ui_opacity(theme.text, bar),
              text_w + 1);
    if (!action[0])
        return false;
    float left = x + w - action_w;
    bool hover = ui_hover(left, y, action_w, h);
    text_draw(list, action, left + 14 * s, ui_baseline(y, h, size), size,
              ui_opacity(hover ? theme.accent_hover : theme.accent, bar), 0);
    return v.bar_live && ui_clicked(left, y, action_w, h);
}

// All chapters, below the name of this one.
static void draw_chapters(DrawList *list, const Book *book)
{
    v.choosing = v.choosing && ui_menu_is_open();
    if (!v.choosing)
        return;
    MenuItem *items = malloc((size_t)book->chapter_count * sizeof *items);
    for (int i = 0; items && i < book->chapter_count; i++) {
        const Chapter *chapter = &book->chapters[i];
        items[i] = (MenuItem){.text = chapter->title, .checked = i == book->reading,
                              .note = !book_can_read(book, i)
                                          ? chapter->path ? "No pages" : "Not downloaded"
                                      : chapter->progress.read ? "Read"
                                      : !chapter->path         ? "Online" : NULL};
    }
    int chosen = ui_menu(list, items, items ? book->chapter_count : 0);
    free(items);
    v.choosing = ui_menu_is_open();
    if (chosen >= 0)
        choose_chapter(book, chosen);
    if (!v.choosing)
        plat_request_redraw();
}

static void show_chapters(void)
{
    Quad box = v.panels[0];
    if (box.w <= 0 || book_update()->chapter_count < 2)
        return;
    v.choosing = true;
    v.pressed = false;
    v.held = 0;
    ui_menu_open(box.x, roundf(EDGE * v.s), box.w, box.h);
}

static void act(const Book *book, Action action)
{
    if (action == DO_NOTHING)
        return;
    if (action == DO_LEAVE)
        leave();
    else if (action == DO_CHOOSE)
        show_chapters();
    else if (action == DO_TURN_AROUND)
        turn_around();
    else if (action == DO_HELP)
        show_help(true);
    else if (action == DO_GO_BACK || action == DO_GO_ON)
        jump_chapter(book, action == DO_GO_ON ? 1 : -1);
    else
        set_view((ReaderView)(action - DO_VIEW));
    plat_request_redraw();
}

static void draw_panels(DrawList *list, const Book *book, float dt)
{
    float opacity = update_bar();
    Tip tip = {0};
    Action action = DO_NOTHING;
    draw_note(list, book, opacity);
    bool replace = draw_damage(list, book, opacity);
    if (opacity > 0) {
        action = draw_top(list, book, opacity, &tip);
        Action other = draw_bottom(list, book, opacity, dt, &tip);
        action = other ? other : action;
    }
    v.bar_live = opacity > 0;
    draw_tip(list, &tip, opacity);
    draw_chapters(list, book);
    if (replace) {
        app_download_again();
        say("Downloading it again");
        plat_request_redraw();
    }
    act(book, action); // may lead to another screen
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

// In the place of the pages, while a website has yet to say what they are.
static void draw_waiting(DrawList *list, const Book *book)
{
    uint64_t now = plat_now_ns();
    if (!v.waiting)
        v.waiting = now;
    if (now - v.waiting < PATIENCE_NS) {
        plat_redraw_at(v.waiting + PATIENCE_NS);
        return;
    }
    char text[150];
    snprintf(text, sizeof text, "Loading from %.100s",
             book->stored.sources[book->online->source].site);
    ui_centered(list, text, v.window_h / 2, 18 * v.s, theme.text_dim);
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

    v.retry_count = 0;
    v.retry = false;
    if (book->damaged && !v.damaged && book->page_count)
        keep_bar(6); // it says so
    v.damaged = book->damaged && (v.damaged || book->page_count);

    if (!book->pages_listed && book->online) {
        draw_waiting(list, book);
    } else if (book->pages_listed && book->page_count == 0 && book->error) {
        ui_centered(list, "This chapter could not be loaded", v.window_h / 2, 18 * v.s,
                    theme.text_normal);
        ui_centered(list, book->error, v.window_h / 2 + 26 * v.s, 13 * v.s, theme.text_dim);
        draw_retry(list, v.window_w / 2, v.window_h / 2 + 46 * v.s);
    } else if (book->pages_listed && book->page_count == 0) {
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
    if (v.retry) {
        book_retry();
        v.waiting = 0;
        plat_request_redraw();
    }
    if (list->title_bar) // pages end below it, where its buttons would be hard to see
        draw_quad(list, (Quad){.y = -(float)list->title_bar, .w = v.window_w,
                               .h = (float)list->title_bar, .color = theme.reader_background});
    bool help = v.help, clicked = ui.clicked, has_pointer = ui.has_pointer;
    if (help) // nothing below the list is under the pointer
        ui.clicked = ui.has_pointer = false;
    draw_panels(list, book, dt); // may lead to another screen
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
    int chapter = chapter_after(book, step);
    bool end = chapter < 0 || chapter >= book->chapter_count;
    if (!book_can_read(book, chapter)) { // never skips a chapter that is missing
        say(!end       ? step > 0 ? "The next chapter is not downloaded"
                                  : "The chapter before is not downloaded"
            : step > 0 ? "This was the last page"
                       : "This is the first page");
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
    case KEY_L:
        v.bar = ui_seconds_from_now(1.3f);
        show_chapters();
        break;
    case KEY_F5:
        book_retry();
        v.waiting = 0;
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
// panels with the buttons, because there is no pointer to do that.
static void on_tap(float x, float y)
{
    int side = y < (EDGE + PANEL) * v.s ? 0 : x < v.window_w / 3 ? -1 : x > v.window_w * 2 / 3 ? 1 : 0;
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

// Moves the knob at the bottom with the pointer, or a finger. Returns whether it did.
static bool on_knob(const Event *event)
{
    Quad track = v.track; // with some room at the ends, as the knob is round
    track.x -= 9 * v.s;
    track.w += 18 * v.s;
    bool on = v.bar_live && v.track.w > 0 && inside(track, event->x, event->y);
    if (event->type == EVENT_TOUCH)
        v.may_seek = on;
    bool follows = event->type == EVENT_SCROLL && event->touch; // a finger
    if ((event->type == EVENT_CLICK && on) || (follows && v.may_seek) ||
        (v.seeking && (follows || event->type == EVENT_POINTER)))
        seek(event->x);
    else if (v.seeking && (event->type == EVENT_RELEASE || event->type == EVENT_FLING))
        v.seeking = v.may_seek = false;
    else
        return false;
    keep_bar(event->touch ? 4 : 1.3f);
    return true;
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
    if (event->type == EVENT_POINTER || event->type == EVENT_CLICK)
        v.pointing = true;
    else if (event->type == EVENT_KEY)
        v.pointing = false;
    if (v.choosing && event->type == EVENT_CLICK)
        return; // for the menu, or to close it
    if (on_knob(event))
        return;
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
        // Clicks on the buttons are dealt with when drawing them.
        v.pressed = !on_panel(event->x, event->y);
        for (int i = 0; i < v.retry_count; i++)
            v.pressed = v.pressed && !inside(v.retries[i], event->x, event->y);
        if (!v.pressed && event->touch)
            keep_bar(4);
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
