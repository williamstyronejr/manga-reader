// Builds a small library on disk and drives the real library screen without a
// window, drawing with the CPU renderer and checking what comes out.
#include "../src/cover.h"
#include "../src/fs.h"
#include "../src/library.h"
#include "../src/library_view.h"
#include "../src/render_cpu.h"
#include "../src/thread.h"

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
    library_view_draw(&list);
    cpu_render(&list, pixels, WIDTH);
}

// Draws until nothing moves and everything on screen is loaded.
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
        quiet = news || redraw || loading ? 0 : quiet + 1;
        SLEEP_MS(1);
    }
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
    library_view_event(&(Event){.type = EVENT_KEY, .key = key});
}

static void write_picture(const char *folder, const char *name, uint32_t color)
{
    enum { W = 40, H = 60, SIZE = 54 + W * H * 3 };
    static unsigned char bmp[SIZE];
    memset(bmp, 0, sizeof bmp);
    memcpy(bmp, "BM", 2);
    uint32_t header[] = {SIZE, 0, 54, 40, W, H, 1 | 24 << 16};
    for (size_t i = 0; i < sizeof header; i++)
        bmp[2 + i] = (unsigned char)(header[i / 4] >> i % 4 * 8);
    for (int i = 0; i < W * H; i++)
        for (int c = 0; c < 3; c++)
            bmp[54 + i * 3 + c] = (unsigned char)(color >> c * 8);
    fs_make_dirs(folder);
    char *path = fs_join(folder, name);
    CHECK(fs_write(path, bmp, sizeof bmp));
    free(path);
}

// The result is good until the next call.
static const char *inside(const char *folder, const char *name)
{
    static char path[256];
    snprintf(path, sizeof path, "%s/%s", folder, name);
    return path;
}

// ---------------------------------------------------------------- Tests

static void test_order(void)
{
    CHECK(fs_natural_compare("Chapter 2", "Chapter 10") < 0);
    CHECK(fs_natural_compare("Chapter 10", "Chapter 10.5") < 0);
    CHECK(fs_natural_compare("007", "7") != 0);
    CHECK(fs_natural_compare("abc", "ABD") < 0);
    CHECK(fs_natural_compare("same", "same") == 0);
    CHECK(cover_is_picture("a.JPG") && cover_is_picture("b.jpeg") && !cover_is_picture("c.txt"));
    CHECK(!cover_is_picture("jpg") && !cover_is_picture(""));
}

int main(void)
{
    test_order();

    char root[64];
    snprintf(root, sizeof root, "library-test-%llx", (unsigned long long)time(NULL));
    char cache[80], books[80];
    snprintf(cache, sizeof cache, "%s/cache", root);
    snprintf(books, sizeof books, "%s/library", root);
    fs_make_dirs(cache);
    SET_ENV("XDG_CACHE_HOME", cache); // Linux
    SET_ENV("HOME", cache);           // macOS
    SET_ENV("LOCALAPPDATA", cache);   // Windows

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

    library_start(books);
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
    press(KEY_ESCAPE);
    settle();
    CHECK(!on_screen(0x7C9CFF));

    // Many more manga, found by a rescan. Far away covers must be let go.
    for (int i = 0; i < 300; i++) {
        char name[32];
        snprintf(name, sizeof name, "Z %d", i);
        write_picture(inside(books, name), "1.bmp", i == 299 ? 0xC000C0 : 0x406080);
    }
    press(KEY_F5);
    library = settle();
    CHECK(library->count == 306);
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
    CHECK(library->count == 306);
    for (int i = 0; i < library->count; i++) // every cover on the right manga
        if (library->manga[i].cover.pixels && library->manga[i].title[0] == 'Z')
            CHECK(near_color(library->manga[i].cover.pixels[COVER_W * COVER_H / 2],
                             i == 305 ? 0xC000C0 : 0x406080));

    // Stopping must not wait for, or trip over, work that is still queued.
    press(KEY_F5);
    draw();
    library_stop();
    draw_list_free(&list);
    puts("ok");
    return EXIT_SUCCESS;
}
