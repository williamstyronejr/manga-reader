// Builds a small library on disk and drives the real screens without a window,
// drawing with the CPU renderer and checking what comes out.
#include "../src/app.h"
#include "../src/book.h"
#include "../src/cover.h"
#include "../src/fs.h"
#include "../src/library.h"
#include "../src/picture.h"
#include "../src/settings.h"
#include "../src/render_cpu.h"
#include "../src/thread.h"

#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#define SLEEP_MS(ms) Sleep(ms)
#define SET_ENV(name, value) _putenv_s(name, value)
#else
#define SLEEP_MS(ms) nanosleep(&(struct timespec){0, (ms) * 1000000L}, NULL)
#define SET_ENV(name, value) setenv(name, value, 1)
#endif

#define CHECK(condition)                                                                  \
    do {                                                                                  \
        if (!(condition)) {                                                               \
            fprintf(stderr, "%s:%d: failed: %s\n", __FILE__, __LINE__, #condition);       \
            exit(EXIT_FAILURE);                                                           \
        }                                                                                 \
    } while (0)

// ---------------------------------------------------------------- Stand-in platform

static Mutex wake_lock = MUTEX_INIT;
static bool woken, redraw;
static uint64_t fake_time = 1;

void plat_wake(void)
{
    mutex_lock(&wake_lock);
    woken = true;
    mutex_unlock(&wake_lock);
}
void plat_request_redraw(void) { redraw = true; }
uint64_t plat_now_ns(void) { return fake_time; }

// ---------------------------------------------------------------- Helpers

enum { WIDTH = 900, HEIGHT = 700 };
static uint32_t pixels[WIDTH * HEIGHT];
static DrawList list;

static void draw(void)
{
    fake_time += 16000000;
    list.width = WIDTH;
    list.height = HEIGHT;
    list.scale = 1;
    list.count = 0;
    list.glyphs = NULL;
    app_draw(&list);
}

// Draws until nothing moves and everything on screen is loaded. Only the last
// frame goes to `pixels`.
static Library *settle(void)
{
    for (int quiet = 0, i = 0; quiet < 3; i++) {
        CHECK(i < 5000);
        redraw = false;
        draw();
        mutex_lock(&wake_lock);
        bool news = woken;
        woken = false;
        mutex_unlock(&wake_lock);
        Library *library = library_update();
        bool loading = library->state == LIBRARY_SCANNING;
        for (int k = 0; k < library->count; k++)
            loading = loading || library->manga[k].state == MANGA_LOADING;
        Book *book = book_update();
        loading = loading || (book->title && !book->progress_known) ||
                  (book->reading >= 0 && !book->pages_listed);
        for (int k = 0; k < book->page_count; k++)
            loading = loading || book->pages[k].state == PAGE_LOADING;
        for (int k = 0; k < book->chapter_count; k++)
            loading = loading || book->chapters[k].pages < 0;
        quiet = news || redraw || loading ? 0 : quiet + 1;
        if (!redraw)
            SLEEP_MS(1);
    }
    cpu_render(&list, pixels, WIDTH);
    return library_update();
}

static bool near_color(uint32_t a, uint32_t b)
{
    for (int shift = 0; shift < 24; shift += 8)
        if (abs((int)(a >> shift & 255) - (int)(b >> shift & 255)) > 6)
            return false;
    return true;
}

static bool on_screen(uint32_t color)
{
    int n = 0;
    for (int i = 0; i < WIDTH * HEIGHT; i++)
        n += near_color(pixels[i], color);
    return n > 100;
}

static void press(Key key)
{
    app_event(&(Event){.type = EVENT_KEY, .key = key});
}

static void click_at(float x, float y)
{
    fake_time += 1000000000; // not a double click
    app_event(&(Event){.type = EVENT_CLICK, .x = x, .y = y});
    app_event(&(Event){.type = EVENT_RELEASE, .x = x, .y = y});
}

static void scroll(float amount, bool smooth, bool zoom)
{
    app_event(&(Event){.type = EVENT_SCROLL, .amount = amount, .smooth = smooth, .zoom = zoom});
}

// The color at a point of the last frame.
static bool color_at(int x, int y, uint32_t color)
{
    return near_color(pixels[y * WIDTH + x], color);
}

// Rows from the top get the color, those from `split` on get `below`.
static void write_page(const char *folder, const char *name, int w, int h, uint32_t color,
                       int split, uint32_t below)
{
    size_t row = ((size_t)w * 3 + 3) / 4 * 4, size = 54 + row * (size_t)h;
    unsigned char *bmp = calloc(1, size);
    CHECK(bmp);
    memcpy(bmp, "BM", 2);
    uint32_t header[] = {(uint32_t)size, 0, 54, 40, (uint32_t)w, (uint32_t)h, 1 | 24 << 16};
    for (size_t i = 0; i < sizeof header; i++)
        bmp[2 + i] = (unsigned char)(header[i / 4] >> i % 4 * 8);
    for (int y = 0; y < h; y++) // stored from the bottom up
        for (int i = 0; i < w * 3; i++)
            bmp[54 + (size_t)(h - 1 - y) * row + (size_t)i] =
                (unsigned char)((y < split ? color : below) >> i % 3 * 8);
    fs_make_dirs(folder);
    char *path = fs_join(folder, name);
    CHECK(fs_write(path, bmp, size));
    free(path);
    free(bmp);
}

static void write_picture(const char *folder, const char *name, uint32_t color)
{
    write_page(folder, name, 40, 60, color, 60, 0);
}

// The result is good until the next call.
static const char *inside(const char *folder, const char *name)
{
    static char path[256];
    snprintf(path, sizeof path, "%s/%s", folder, name);
    return path;
}

// ---------------------------------------------------------------- Tests

// 40 x 60 pixels: teal; and nothing on top of 0xC00000, losslessly.
static const char teal_webp[] =
    "\x52\x49\x46\x46\x50\x00\x00\x00\x57\x45\x42\x50\x56\x50\x38\x20\x44\x00\x00\x00"
    "\xB0\x03\x00\x9D\x01\x2A\x28\x00\x3C\x00\x3E\x31\x18\x8B\x44\x22\x21\xA1\x11\x54"
    "\x00\x20\x03\x04\xB3\x80\x3B\x00\x7E\x00\x00\x1F\xED\x31\x8E\x1F\x06\x60\x00\xFE"
    "\xA4\xD7\xFF\xFE\x71\x2C\x75\x3B\xBB\xB3\xFF\xFF\xD8\x02\x7D\x72\xEF\xD8\x02\x7F"
    "\xD7\xCE\x20\x20\x00\x00\x00\x00";
static const char half_webp[] =
    "\x52\x49\x46\x46\x26\x00\x00\x00\x57\x45\x42\x50\x56\x50\x38\x4C\x19\x00\x00\x00"
    "\x2F\x27\xC0\x0E\x10\x0F\x10\x03\x1C\xF3\x1F\x0C\xB1\x60\x92\xBF\x74\x06\xBB\x23"
    "\xFA\x9F\xA1\x46\x01\x00";

static void test_webp(const char *folder)
{
    fs_make_dirs(folder);
    char *path = fs_join(folder, "1.jpg"); // the wrong extension does not matter
    int w = 0, h = 0;
    CHECK(fs_write(path, teal_webp, sizeof teal_webp - 1));
    unsigned char *rgb = picture_load(path, &w, &h);
    CHECK(rgb && w == 40 && h == 60);
    CHECK(near_color((uint32_t)(rgb[0] << 16 | rgb[1] << 8 | rgb[2]), 0x00C0C0));
    free(rgb);

    CHECK(fs_write(path, half_webp, sizeof half_webp - 1));
    rgb = picture_load(path, &w, &h);
    CHECK(rgb && w == 40 && h == 60);
    CHECK(rgb[0] == 255 && rgb[1] == 255 && rgb[2] == 255); // see-through becomes white
    unsigned char *last = rgb + (40 * 60 - 1) * 3;
    CHECK(last[0] == 0xC0 && last[1] == 0 && last[2] == 0);
    free(rgb);

    CHECK(fs_write(path, teal_webp, 40)); // cut off
    CHECK(!picture_load(path, &w, &h));
    free(path);
}

static void test_order(void)
{
    CHECK(fs_natural_compare("Chapter 2", "Chapter 10") < 0);
    CHECK(fs_natural_compare("Chapter 10", "Chapter 10.5") < 0);
    CHECK(fs_natural_compare("007", "7") != 0);
    CHECK(fs_natural_compare("abc", "ABD") < 0);
    CHECK(fs_natural_compare("same", "same") == 0);
    CHECK(picture_is_supported("a.JPG") && picture_is_supported("b.jpeg"));
    CHECK(picture_is_supported("d.webp") && !picture_is_supported("c.txt"));
    CHECK(!picture_is_supported("jpg") && !picture_is_supported(""));
}

enum { RED = 0xC00000, GREEN = 0x00C000, BLUE = 0x0000C0, YELLOW = 0xC0C000, PINK = 0xC000C0 };

static void write_book(const char *folder)
{
    char path[200];
    snprintf(path, sizeof path, "%s/Chapter 1", folder);
    write_picture(path, "1.bmp", RED);
    write_picture(path, "2.bmp", GREEN);
    write_picture(path, "10.bmp", BLUE);
    CHECK(fs_write(inside(path, "notes.txt"), "x", 1));
    snprintf(path, sizeof path, "%s/Chapter 2", folder); // nothing to read
    fs_make_dirs(path);
    // A strip of more than one part, then a page that cannot be decoded.
    snprintf(path, sizeof path, "%s/Chapter 3", folder);
    write_page(path, "1.bmp", 100, 2500, YELLOW, 1500, PINK);
    CHECK(fs_write(inside(path, "2.jpg"), "\xFF\xD8\xFF not a picture", 18));
    // Large enough to be halved, and wide.
    snprintf(path, sizeof path, "%s/Chapter 10", folder);
    write_page(path, "1.bmp", 4500, 300, GREEN, 150, BLUE);
}

static bool saved(const char *text)
{
    char *folder = fs_config_dir(), *path = fs_join(folder, "settings.txt");
    size_t size = 0;
    char *file = (char *)fs_read(path, 1000, &size);
    bool same = file && size == strlen(text) && memcmp(file, text, size) == 0;
    free(file);
    free(path);
    free(folder);
    return same;
}

// Starts and ends on the list of chapters, with the first one selected.
static void test_options(void)
{
    const int x = WIDTH / 2, y = HEIGHT / 2, left = 200, right = 700;
    Book *book = book_update();
    press(KEY_HOME);
    press(KEY_ENTER);
    press(KEY_2);
    press(KEY_HOME); // not where we left off
    settle();
    CHECK(saved("view dual\ndirection left-to-right\n"));
    CHECK(color_at(left, y, RED) && color_at(right, y, GREEN));
    CHECK(color_at(x - 2, y, RED) && color_at(x + 1, y, GREEN)); // no gap
    press(KEY_RIGHT);
    settle();
    CHECK(color_at(x, y, BLUE) && !color_at(left, y, BLUE)); // one is left
    press(KEY_LEFT);
    settle();
    CHECK(color_at(left, y, RED) && color_at(right, y, GREEN));

    // Right to left: the first page is on the right, and left is onward.
    press(KEY_HOME);
    press(KEY_D);
    settle();
    CHECK(saved("view dual\ndirection right-to-left\n"));
    CHECK(color_at(left, y, GREEN) && color_at(right, y, RED));
    press(KEY_S); // other pairs
    settle();
    CHECK(color_at(left, y, BLUE) && color_at(right, y, GREEN));
    press(KEY_HOME);
    settle();
    click_at(WIDTH * 0.1f, y);
    settle();
    CHECK(color_at(x, y, BLUE));
    click_at(WIDTH * 0.9f, y);
    settle();
    CHECK(color_at(left, y, GREEN) && color_at(right, y, RED));

    // A strip and a broken page do not go together.
    press(KEY_END);
    settle();
    press(KEY_LEFT);
    settle();
    CHECK(book->reading == 2 && color_at(x, y, YELLOW));
    press(KEY_LEFT);
    settle();
    CHECK(book->reading == 2 && !color_at(x, y, PINK));
    press(KEY_RIGHT);
    settle();
    CHECK(book->reading == 2 && color_at(x, HEIGHT - 60, PINK));
    press(KEY_BACK);

    // Everything below each other, chosen with the button on screen. A page is
    // 800 wide and 1200 high.
    press(KEY_HOME);
    press(KEY_ENTER);
    press(KEY_HOME);
    settle();
    app_event(&(Event){.type = EVENT_POINTER, .x = WIDTH - 30, .y = 20});
    draw();
    click_at(WIDTH - 30, 20);
    settle();
    CHECK(settings_get()->view == VIEW_STRIP);
    CHECK(book->pages[0].state == PAGE_LOADED && book->pages[1].state == PAGE_LOADED);
    CHECK(color_at(x, y, RED) && color_at(60, y, RED) && !color_at(40, y, RED));
    scroll(850, false, false);
    settle();
    CHECK(color_at(x, 340, RED) && color_at(x, 360, GREEN));
    press(KEY_RIGHT);
    settle();
    CHECK(color_at(x, 60, GREEN));
    scroll(-100, true, false); // back over the top of the page
    settle();
    CHECK(color_at(x, 90, RED) && color_at(x, 110, GREEN));
    for (int i = 0; i < 40; i++) { // does not run on into the next chapter
        scroll(120, false, false);
        draw();
    }
    settle();
    CHECK(book->reading == 0 && color_at(x, 60, BLUE) && color_at(x, HEIGHT - 60, BLUE));
    fake_time += 1000000000;
    press(KEY_DOWN); // but after a rest it does
    settle();
    CHECK(book->reading == 2 && color_at(x, 60, YELLOW));
    press(KEY_UP);
    settle();
    CHECK(book->reading == 0 && color_at(x, 60, BLUE) && color_at(x, HEIGHT - 60, BLUE));
    for (int i = 0; i < 6; i++)
        press(KEY_ZOOM_OUT);
    settle();
    // Now 240 by 360: the end of the first page and all of the others.
    CHECK(color_at(x, 500, BLUE) && color_at(x, 200, GREEN) && !color_at(left, 200, GREEN));

    // Changing the view stays at the page.
    press(KEY_HOME);
    press(KEY_ZOOM_RESET);
    settle();
    press(KEY_RIGHT);
    settle();
    press(KEY_1);
    settle();
    CHECK(color_at(x, y, GREEN) && !color_at(60, y, GREEN));
    press(KEY_D);
    settle();
    CHECK(saved("view single\ndirection left-to-right\n"));
    press(KEY_BACK);
    settle();
}

// Starts and ends on the list of chapters.
static void test_progress(void)
{
    const int x = WIDTH / 2, y = HEIGHT / 2;
    const float button_x = 100, button_y = 440;
    Book *book = book_update();
    // Everything has been opened by now. Forget all of it.
    for (int i = 0; i < book->chapter_count; i++)
        book_mark(i, false);
    for (int i = 0; i < book->chapter_count; i++)
        CHECK(!book->chapters[i].progress.read && book->chapters[i].progress.page == 0);

    // Leaving in the middle: coming back leads to the same page.
    press(KEY_HOME);
    press(KEY_ENTER);
    settle();
    CHECK(color_at(x, y, RED));
    press(KEY_RIGHT);
    settle();
    press(KEY_BACK);
    settle();
    const Progress *first = &book->chapters[0].progress;
    CHECK(first->page == 1 && !first->read && first->last_read > 0);
    press(KEY_F5); // from the database this time
    settle();
    first = &book->chapters[0].progress;
    CHECK(first->page == 1 && !first->read && first->last_read > 0);
    click_at(button_x, button_y);
    settle();
    CHECK(book->reading == 0 && color_at(x, y, GREEN));

    // The last page makes it read, and going on leads to the next chapter,
    // which is not the empty one.
    press(KEY_RIGHT);
    settle();
    CHECK(color_at(x, y, BLUE));
    press(KEY_BACK);
    settle();
    CHECK(book->chapters[0].progress.read && book->chapters[0].progress.page == 0);
    click_at(button_x, button_y);
    settle();
    CHECK(book->reading == 2 && color_at(x, 5, YELLOW));

    // Going back into a chapter leads to its end, but does not make it read.
    book_mark(0, false);
    press(KEY_LEFT);
    settle();
    CHECK(book->reading == 0 && color_at(x, y, BLUE) && !book->chapters[0].progress.read);
    press(KEY_RIGHT); // going on from there does
    settle();
    CHECK(book->reading == 2 && book->chapters[0].progress.read);

    // Also the place on a long page counts.
    fake_time += 2000000000;
    for (int i = 0; i < 95; i++) {
        scroll(120, false, false);
        draw();
    }
    settle();
    CHECK(color_at(x, HEIGHT - 60, PINK) && color_at(x, 5, YELLOW));
    static uint32_t before[WIDTH * 100];
    memcpy(before, pixels + WIDTH * 300, sizeof before);
    press(KEY_BACK);
    press(KEY_F5);
    settle();
    CHECK(book->chapters[2].progress.place > 0.4f && !book->chapters[2].progress.read);
    click_at(button_x, button_y);
    settle();
    CHECK(book->reading == 2 && memcmp(before, pixels + WIDTH * 300, sizeof before) == 0);
    press(KEY_3); // and the strip starts at the page where we are
    settle();
    press(KEY_1);
    settle();
    press(KEY_BACK);
    settle();

    // Marking by hand, with the key and with the button in the row.
    CHECK(!book->chapters[2].progress.read);
    press(KEY_R);
    CHECK(book->chapters[2].progress.read && book->chapters[2].progress.page == 0);
    app_event(&(Event){.type = EVENT_POINTER, .x = WIDTH - 60, .y = 178});
    draw();
    click_at(WIDTH - 60, 178);
    settle();
    CHECK(book->reading == -1 && !book->chapters[0].progress.read);
    app_event(&(Event){.type = EVENT_POINTER_LEFT});
    press(KEY_F5);
    settle();
    CHECK(!book->chapters[0].progress.read && book->chapters[2].progress.read);
}

// The first number that a query on the database gives.
static int ask(const char *sql)
{
    char *folder = fs_data_dir(), *path = fs_join(folder, "library.db");
    sqlite3 *db;
    sqlite3_stmt *query;
    CHECK(sqlite3_open(path, &db) == SQLITE_OK);
    CHECK(sqlite3_prepare_v2(db, sql, -1, &query, NULL) == SQLITE_OK);
    int answer = sqlite3_step(query) == SQLITE_ROW ? sqlite3_column_int(query, 0) : -1;
    sqlite3_finalize(query);
    sqlite3_close(db);
    free(path);
    free(folder);
    return answer;
}

static void open_first(void)
{
    settle();
    press(KEY_HOME);
    settle();
    click_at(100, 200);
    settle();
}

// After the program has ended once, with the progress from test_progress.
static void test_restart(const char *books)
{
    app_start(books);
    open_first();
    Book *book = book_update();
    CHECK(strcmp(book->title, "A book") == 0 && book->chapters[2].progress.read);
    // Ending the program while reading saves the page.
    press(KEY_HOME);
    press(KEY_ENTER);
    settle();
    press(KEY_HOME);
    settle();
    press(KEY_RIGHT);
    settle();
    app_stop();

    // The same library by another name.
    char other[300];
    snprintf(other, sizeof other, "%s/../library/", books);
    app_start(other);
    open_first();
    CHECK(book->chapters[0].progress.page == 1 && book->chapters[2].progress.read);
    app_stop();

    CHECK(ask("SELECT count(*) FROM library") == 1);
    CHECK(ask("SELECT count(*) FROM pragma_foreign_key_check") == 0);
    CHECK(ask("SELECT count(*) FROM history WHERE ended < started") == 0);
    CHECK(ask("SELECT count(*) FROM history") > 5);

    // A file from a future version is not touched.
    CHECK(ask("SELECT count(*) FROM chapter WHERE read") > 0);
    int saves = ask("SELECT count(*) FROM history");
    ask("PRAGMA user_version = 999");
    app_start(books);
    open_first();
    CHECK(book->progress_known && !book->chapters[2].progress.read);
    press(KEY_ENTER);
    settle();
    app_stop();
    CHECK(ask("PRAGMA user_version") == 999 && ask("SELECT count(*) FROM history") == saves);

    // Without a usable database everything still works, and it is left alone.
    char *folder = fs_data_dir(), *path = fs_join(folder, "library.db");
    char junk[5000];
    memset(junk, 'x', sizeof junk);
    CHECK(fs_write(path, junk, sizeof junk));
    app_start(books);
    open_first();
    CHECK(book->progress_known && !book->chapters[2].progress.read);
    press(KEY_HOME);
    press(KEY_ENTER);
    settle();
    CHECK(color_at(WIDTH / 2, HEIGHT / 2, RED));
    app_stop();
    size_t size = 0;
    unsigned char *file = fs_read(path, sizeof junk, &size);
    CHECK(file && size == sizeof junk && memcmp(file, junk, size) == 0);
    free(file);
    free(path);
    free(folder);
}

// Starts and ends in the library, with the book as the first manga.
static void test_reading(const char *folder)
{
    const int x = WIDTH / 2, y = HEIGHT / 2;
    Book *book = book_update();
    CHECK(!book->title);

    // Clicking the first cover shows its chapters.
    click_at(100, 200);
    settle();
    CHECK(book->title && strcmp(book->title, "A book") == 0);
    CHECK(book->chapter_count == 4 && book->reading == -1);
    CHECK(strcmp(book->chapters[3].title, "Chapter 10") == 0);
    CHECK(book->chapters[0].pages == 3 && book->chapters[1].pages == 0 &&
          book->chapters[2].pages == 2);
    CHECK(color_at(100, 200, RED)); // the cover

    // The second half of a double click must not open a chapter.
    press(KEY_BACK);
    click_at(100, 200);
    draw();
    app_event(&(Event){.type = EVENT_CLICK, .x = 400, .y = 178});
    settle();
    CHECK(book->reading == -1);

    // Clicking the first chapter opens it.
    click_at(400, 178);
    settle();
    CHECK(book->reading == 0 && book->page_count == 3);
    CHECK(color_at(x, y, RED));
    CHECK(!color_at(50, y, RED)); // the page keeps its shape

    press(KEY_RIGHT);
    settle();
    CHECK(color_at(x, y, GREEN));
    click_at(WIDTH * 0.8f, y);
    settle();
    CHECK(color_at(x, y, BLUE));
    click_at(WIDTH * 0.1f, y);
    settle();
    CHECK(color_at(x, y, GREEN));
    scroll(120, false, false); // the page fits, so the wheel turns it
    settle();
    CHECK(color_at(x, y, BLUE));

    // On to the next chapter that has pages. The strip scrolls.
    press(KEY_PAGE_DOWN);
    settle();
    CHECK(book->reading == 2 && color_at(x, y, YELLOW) && book->pages[0].part_count == 3);
    CHECK(book->pages[1].state == PAGE_BROKEN);
    for (int i = 0; i < 100 && !color_at(x, y, PINK); i++) {
        scroll(120, false, false);
        settle();
    }
    CHECK(color_at(x, y, PINK) && color_at(x, 5, YELLOW)); // sharp where the colors meet
    press(KEY_END);
    settle();
    press(KEY_LEFT); // back from the broken page: at the bottom of the strip
    settle();
    CHECK(color_at(x, HEIGHT - 60, PINK));
    press(KEY_HOME);
    settle();
    CHECK(color_at(x, y, YELLOW));

    // Backwards over the empty chapter, to the last page of the first.
    press(KEY_UP);
    settle();
    CHECK(book->reading == 0 && color_at(x, y, BLUE));

    // One long touchpad gesture turns one page.
    press(KEY_HOME);
    settle();
    for (int i = 0; i < 50; i++) {
        scroll(20, true, false);
        draw();
    }
    settle();
    CHECK(color_at(x, y, GREEN));

    // Zoomed in, dragging moves the page instead of turning it.
    app_event(&(Event){.type = EVENT_POINTER, .x = x, .y = y});
    for (int i = 0; i < 5; i++)
        scroll(-120, false, true);
    settle();
    CHECK(color_at(50, y, GREEN));
    fake_time += 1000000000;
    app_event(&(Event){.type = EVENT_CLICK, .x = x, .y = y});
    app_event(&(Event){.type = EVENT_POINTER, .x = 10, .y = 10});
    app_event(&(Event){.type = EVENT_RELEASE, .x = 10, .y = 10});
    settle();
    CHECK(color_at(x, y, GREEN));
    press(KEY_ZOOM_RESET);
    settle();
    CHECK(!color_at(50, y, GREEN));

    // The very last page: nothing after it.
    press(KEY_BACK);
    settle();
    CHECK(book->reading == -1 && book->page_count == 0);
    press(KEY_END);
    press(KEY_ENTER);
    settle();
    CHECK(book->reading == 3 && book->pages[0].width == 2250);
    CHECK(color_at(x, y - 15, GREEN) && color_at(x, y + 15, BLUE));
    press(KEY_RIGHT);
    settle();
    CHECK(book->reading == 3);

    // Leaving with the button on screen, once moving the pointer has shown it.
    app_event(&(Event){.type = EVENT_POINTER, .x = 40, .y = 20});
    draw();
    click_at(40, 20);
    settle();
    CHECK(book->reading == -1 && book->title);

    test_options();

    test_progress();

    // A new chapter shows up after F5.
    write_picture(inside(folder, "Chapter 11"), "1.bmp", RED);
    press(KEY_F5);
    settle();
    CHECK(book->chapter_count == 5);

    // Going everywhere without waiting for anything.
    static const Key keys[] = {KEY_ENTER, KEY_RIGHT, KEY_RIGHT, KEY_BACK, KEY_DOWN, KEY_ENTER,
                               KEY_LEFT, KEY_END, KEY_RIGHT, KEY_BACK, KEY_F5, KEY_BACK, KEY_F5,
                               KEY_RIGHT, KEY_ENTER, KEY_PAGE_DOWN, KEY_BACK, KEY_BACK,
                               KEY_ENTER, KEY_3, KEY_END, KEY_UP, KEY_2, KEY_LEFT, KEY_S, KEY_D,
                               KEY_ZOOM_OUT, KEY_3, KEY_PAGE_DOWN, KEY_ZOOM_IN, KEY_1};
    for (int i = 0; i < 600; i++) {
        press(keys[i * 7 % (int)(sizeof keys / sizeof *keys)]);
        press(keys[i % (int)(sizeof keys / sizeof *keys)]);
        draw();
        if (i % 5 == 0)
            SLEEP_MS(1);
    }
    settle();
    settings_set((Settings){0});
    while (book->title) {
        press(KEY_BACK);
        settle();
    }
    press(KEY_F5);
    settle();
}

int main(void)
{
    test_order();

    char root[64];
    snprintf(root, sizeof root, "app-test-%llx", (unsigned long long)time(NULL));
    char cache[80], books[80];
    snprintf(cache, sizeof cache, "%s/cache", root);
    snprintf(books, sizeof books, "%s/library", root);
    fs_make_dirs(cache);
    test_webp(inside(root, "webp"));
    SET_ENV("XDG_CACHE_HOME", cache); // Linux
    SET_ENV("HOME", cache);           // macOS
    SET_ENV("LOCALAPPDATA", cache);   // Windows
    SET_ENV("XDG_CONFIG_HOME", cache);
    SET_ENV("APPDATA", cache);
    SET_ENV("XDG_DATA_HOME", cache);

    write_picture(inside(books, "B 10/Chapter 1"), "1.bmp", 0xC00000);
    write_picture(inside(books, "B 2/Chapter 1"), "1.bmp", 0x00C000);
    write_picture(inside(books, "B 2/Chapter 1"), "2.bmp", 0x123456);
    write_picture(inside(books, "B 2/Chapter 2"), "1.bmp", 0x123456);
    write_picture(inside(books, "A \xE9\x80\xB2\xE6\x92\x83 \xC3\xA9"), "1.bmp", 0x0000C0);
    write_picture(inside(books, "C cover/Chapter 1"), "1.bmp", 0x123456);
    write_picture(inside(books, "C cover"), "cover.bmp", 0xC0C000);
    fs_make_dirs(inside(books, "D empty"));
    fs_make_dirs(inside(books, "E broken"));
    CHECK(fs_write(inside(books, "E broken/1.jpg"), "\xFF\xD8\xFF not a picture", 18));
    CHECK(fs_write(inside(books, "not a folder.txt"), "x", 1));

    app_start(books);
    Library *library = settle();
    CHECK(library->state == LIBRARY_READY);
    CHECK(library->count == 6);
    CHECK(strcmp(library->manga[0].title, "A \xE9\x80\xB2\xE6\x92\x83 \xC3\xA9") == 0);
    CHECK(strcmp(library->manga[1].title, "B 2") == 0);
    CHECK(strcmp(library->manga[2].title, "B 10") == 0);
    CHECK(library->manga[0].chapters == 1 && library->manga[1].chapters == 2);
    CHECK(library->manga[4].chapters == 0 && !library->manga[4].cover.width);
    CHECK(!library->manga[5].cover.width);
    CHECK(on_screen(0x0000C0) && on_screen(0x00C000) && on_screen(0xC00000) &&
          on_screen(0xC0C000));
    CHECK(!on_screen(0x123456)); // pages that must not have been chosen

    // Selecting shows the ring; Escape removes it.
    CHECK(!on_screen(0x7C9CFF));
    press(KEY_RIGHT);
    settle();
    CHECK(on_screen(0x7C9CFF));
    press(KEY_BACK);
    settle();
    CHECK(!on_screen(0x7C9CFF));

    // Pages without a chapter folder are one chapter.
    press(KEY_RIGHT);
    press(KEY_ENTER);
    settle();
    CHECK(book_update()->chapter_count == 1 && book_update()->chapters[0].pages == 1);
    press(KEY_ENTER);
    settle();
    CHECK(color_at(WIDTH / 2, HEIGHT / 2, 0x0000C0));
    press(KEY_BACK);
    press(KEY_BACK);

    char *book = fs_join(books, "A book");
    write_book(book);
    press(KEY_F5);
    settle();
    test_reading(book);
    free(book);

    // Many more manga, found by a rescan. Far away covers must be let go.
    for (int i = 0; i < 300; i++) {
        char name[32];
        snprintf(name, sizeof name, "Z %d", i);
        write_picture(inside(books, name), "1.bmp", i == 299 ? 0xC000C0 : 0x406080);
    }
    press(KEY_F5);
    library = settle();
    CHECK(library->count == 307);
    CHECK(library->manga[0].cover.width);
    press(KEY_END);
    library = settle();
    CHECK(on_screen(0xC000C0)); // Z 299 is last, and its cover is there
    CHECK(!library->manga[0].cover.width);
    int loaded = 0;
    for (int i = 0; i < library->count; i++)
        loaded += library->manga[i].cover.width > 0;
    CHECK(loaded < 100);
    press(KEY_HOME);
    library = settle();
    CHECK(library->manga[0].cover.width && on_screen(0x0000C0));

    // Rescans while covers are loading and the view is moving.
    for (int i = 0; i < 200; i++) {
        press(i % 9 == 0 ? KEY_F5 : i % 40 < 20 ? KEY_PAGE_DOWN : KEY_PAGE_UP);
        draw();
        if (i % 3 == 0)
            SLEEP_MS(1);
    }
    library = settle();
    CHECK(library->count == 307);
    for (int i = 0; i < library->count; i++) // every cover on the right manga
        if (library->manga[i].cover.pixels && library->manga[i].title[0] == 'Z')
            CHECK(near_color(library->manga[i].cover.pixels[COVER_W * COVER_H / 2],
                             i == 306 ? 0xC000C0 : 0x406080));

    // Stopping must not wait for, or trip over, work that is still queued.
    press(KEY_F5);
    draw();
    app_stop();

    test_restart(books);
    draw_list_free(&list);
    puts("ok");
    return EXIT_SUCCESS;
}
