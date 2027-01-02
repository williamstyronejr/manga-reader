// Builds a small library on disk and drives the real screens without a window,
// drawing with the CPU renderer and checking what comes out.
#include "../src/app.h"
#include "../src/book.h"
#include "../src/config.h"
#include "../src/cover.h"
#include "../src/download.h"
#include "../src/fs.h"
#include "../src/glass_layers.h"
#include "../src/last_frame.h"
#include "../src/http.h"
#include "../src/json.h"
#include "../src/language.h"
#include "../src/library.h"
#include "../src/library_view.h"
#include "../src/names.h"
#include "../src/news.h"
#include "../src/online.h"
#include "../src/publications.h"
#include "../src/picture.h"
#include "../src/recent.h"
#include "../src/remove.h"
#include "../src/settings.h"
#include "../src/render_cpu.h"
#include "../src/search.h"
#include "../src/sidebar.h"
#include "../src/store.h"
#include "../src/system_font.h"
#include "../src/tags.h"
#include "../src/textbox.h"
#include "../src/text.h"
#include "../src/thread.h"
#include "../src/theme.h"
#include "../src/touch.h"
#include "../src/ui.h"
#include "../src/zip.h"
#include "pictures.h"

#include <math.h>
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

#ifdef __APPLE__
enum { MAC = 1 };
#else
enum { MAC = 0 };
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
static bool woken, redraw, typing;
static uint64_t fake_time = 1, redraw_at;
static int pastes;

void plat_wake(void)
{
    mutex_lock(&wake_lock);
    woken = true;
    mutex_unlock(&wake_lock);
}
void plat_request_redraw(void) { redraw = true; }
void plat_redraw_at(uint64_t ns) { redraw_at = !redraw_at || ns < redraw_at ? ns : redraw_at; }
void plat_paste(void) { pastes++; }
void plat_text_input(bool on) { typing = on; }
static int notices; // counted
static char last_notice[1000];
void plat_notify(const char *title, const char *text)
{
    CHECK(strcmp(title, "New chapters") == 0);
    notices++;
    snprintf(last_notice, sizeof last_notice, "%s", text);
}
uint64_t plat_elapsed_ns(void) { return plat_now_ns(); }
uint64_t plat_now_ns(void)
{
    mutex_lock(&wake_lock);
    uint64_t now = fake_time;
    mutex_unlock(&wake_lock);
    return now;
}
static void pass_time(uint64_t ns)
{
    mutex_lock(&wake_lock);
    fake_time += ns;
    mutex_unlock(&wake_lock);
}

// ---------------------------------------------------------------- Stand-in fonts

static Mutex font_lock = MUTEX_INIT;
static int font_asks, font_blocked; // counted; while blocked, looking for a font takes long

// The built-in font once more, in which U+9032 looks like an H. It has nothing else
// that the built-in one lacks.
bool system_font(uint32_t letter, int attempt, SystemFont *font)
{
    extern const unsigned char font_data[];
    static unsigned char *copy;
    for (bool wait = true; wait;) {
        mutex_lock(&font_lock);
        wait = font_blocked;
        font_asks += !wait && attempt == 0;
        mutex_unlock(&font_lock);
        if (wait)
            SLEEP_MS(1);
    }
    if (attempt == 0) { // something broken goes first
        static const unsigned char broken[64] = "not a font";
        *font = (SystemFont){broken, 0};
        return true;
    }
    if (attempt > 1 || letter == 0x2603)
        return false;
#define READ32(p) ((uint32_t)(p)[0] << 24 | (uint32_t)(p)[1] << 16 | (uint32_t)(p)[2] << 8 | (p)[3])
    if (!copy) {
        size_t size = 0;
        const unsigned char *cmap = NULL;
        for (int i = 0; i < font_data[5]; i++) {
            const unsigned char *table = font_data + 12 + 16 * i;
            size_t end = READ32(table + 8) + READ32(table + 12);
            size = end > size ? end : size;
            if (memcmp(table, "cmap", 4) == 0)
                cmap = font_data + READ32(table + 8);
        }
        CHECK(cmap && (copy = malloc(size)));
        memcpy(copy, font_data, size);
        for (int i = 0; i < cmap[3]; i++) {
            unsigned char *map = copy + (cmap - font_data) + READ32(cmap + 8 + 8 * i);
            if (map[1] != 12) // ranges of letters: first, last, picture of the first
                continue;
            unsigned char *range = map + 16;
            uint32_t picture = 0;
            for (; READ32(range) < 0x9032; range += 12)
                if (READ32(range) <= 'H' && READ32(range + 4) >= 'H')
                    picture = READ32(range + 8) + 'H' - READ32(range);
            unsigned char now[] = {0, 0, 0x90, 0x32, 0, 0, 0x90, 0x32,
                                   0, 0, (unsigned char)(picture >> 8), (unsigned char)picture};
            memcpy(range, now, sizeof now);
        }
    }
    *font = (SystemFont){copy, 0};
    return true;
}

// ---------------------------------------------------------------- Stand-in web

static struct {
    Mutex lock;
    bool down;       // no answers at all
    bool closed;     // for maintenance
    int busy;        // so many times: come back later
    int broken_page; // the server does not have this one; -1: it has them all
    bool more;       // one more chapter than before
    bool completed;  // the first manga is, with chapter 2.5
    bool slow;       // pages do not come until it is over
    int covers;      // so many of them come, the others wait; -1: they all come
    int pages, asked, reports, searches; // counted
    int marks, look_ups; // counted: requests about many manga, and about one
    int erotica;     // whether the last search asked for it
} web = {.lock = MUTEX_INIT, .broken_page = -1, .covers = -1};

#define WEB(change)                                                                       \
    do {                                                                                  \
        mutex_lock(&web.lock);                                                            \
        change;                                                                           \
        mutex_unlock(&web.lock);                                                          \
    } while (0)

struct Http {
    int nothing;
};

Http *http_open(void) { return calloc(1, sizeof(Http)); }
void http_close(Http *http) { free(http); }

static HttpAnswer answer(int status, const void *data, size_t size)
{
    HttpAnswer a = {.status = status, .data = malloc(size + 1), .size = size};
    CHECK(a.data);
    memcpy(a.data, data, size);
    a.data[size] = 0;
    return a;
}
static HttpAnswer answer_text(const char *text) { return answer(200, text, strlen(text)); }

#define UUID(n) "0000000" #n "-0000-4000-8000-00000000000a"
#define LINK(n) "https://mangadex.org/title/" UUID(n)

// A chapter as MangaDex describes it.
static void print_chapter(char *text, size_t size, int id, const char *volume, const char *number,
                          const char *title, const char *language, int pages, const char *external)
{
    size_t used = strlen(text);
    snprintf(text + used, size - used,
             "%s{\"id\":\"%08d-0000-4000-8000-00000000000c\",\"type\":\"chapter\",\"attributes\":{"
             "\"volume\":%s,\"chapter\":%s,\"title\":%s,\"translatedLanguage\":\"%s\","
             "\"externalUrl\":%s,\"isUnavailable\":false,\"pages\":%d},\"relationships\":["
             "{\"id\":\"x\",\"type\":\"scanlation_group\",\"attributes\":{\"name\":\"One\"}},"
             "{\"id\":\"y\",\"type\":\"user\"},"
             "{\"id\":\"x\",\"type\":\"scanlation_group\",\"attributes\":{\"name\":\"Two\"}}]}",
             used && text[used - 1] == '}' ? "," : "", id, volume, number, title, language,
             external, pages);
}

// Of the second manga, every volume starts with chapter 1.
static const char *status_of(int id, bool completed)
{
    return id == 2 ? "\"status\":\"completed\",\"lastVolume\":\"2\",\"lastChapter\":\"1\","
                     "\"chapterNumbersResetOnNewVolume\":true,"
           : id == 1 && completed
               ? "\"status\":\"completed\",\"lastVolume\":null,\"lastChapter\":\"2.5\","
               : "\"status\":\"ongoing\",\"lastVolume\":\"\",\"lastChapter\":null,";
}

static HttpAnswer page_picture(int page)
{
    static const uint32_t colors[] = {0xC00000, 0x00C000, 0x0000C0};
    enum { W = 40, H = 60, SIZE = 54 + W * H * 3 };
    unsigned char bmp[SIZE] = "BM";
    const uint32_t header[] = {SIZE, 0, 54, 40, W, H, 1 | 24 << 16};
    for (size_t i = 0; i < sizeof header; i++)
        bmp[2 + i] = (unsigned char)(header[i / 4] >> i % 4 * 8);
    for (int i = 0; i < W * H * 3; i++)
        bmp[54 + i] = (unsigned char)(colors[page % 3] >> i % 3 * 8);
    return answer(200, bmp, SIZE);
}

// 25 of them for "many", in two pages, of which the second repeats one; the usual one
// and one with little known about it for "new adv"; else nothing.
static HttpAnswer find_answer(int skip, const char *words)
{
    WEB(web.searches++);
    CHECK(strstr(words, "&includes%5B%5D=cover_art&includes%5B%5D=author"));
    CHECK(strstr(words, "&contentRating%5B%5D=safe&contentRating%5B%5D=suggestive"));
    WEB(web.erotica = strstr(words, "=erotica") != NULL);
    char text[12000] = "{\"data\":[";
    bool many = strncmp(words, "many&", 5) == 0;
    int total = many ? 25 : strncmp(words, "new%20adv&", 10) == 0 ? 2 : 0;
    int first = skip ? skip - 1 : 0, last = skip + 20 < total ? skip + 20 : total;
    for (int i = first; i < last; i++) {
        size_t used = strlen(text);
        const char *comma = i > first ? "," : "";
        if (many)
            snprintf(text + used, sizeof text - used,
                     "%s{\"id\":\"000000%02d-0000-4000-8000-00000000000b\",\"attributes\":{"
                     "\"title\":{\"en\":\"Many %d\"}},\"relationships\":[{\"type\":\"cover_art\","
                     "\"attributes\":{\"fileName\":\"c.png\"}}]}", comma, i, i);
        else if (i == 0)
            snprintf(text + used, sizeof text - used,
                     "{\"id\":\"" UUID(1) "\",\"attributes\":{\"title\":{\"en\":\"New Adventure\"},"
                     "\"altTitles\":[{\"en\":\"Other\"}],\"description\":{\"en\":\"A **bold**\\n\\n"
                     "[tale](https://x.example).\\n---\\nLinks\"},\"status\":\"hiatus\",\"year\":1999,"
                     "\"availableTranslatedLanguages\":[\"fr\",\"en\"]},\"relationships\":["
                     "{\"type\":\"author\",\"attributes\":{\"name\":\"Ann (\xE9\x80\xB2)\"}},"
                     "{\"type\":\"author\",\"attributes\":{\"name\":\"Bob (Circle)\"}},"
                     "{\"type\":\"cover_art\",\"attributes\":{\"fileName\":\"c.png\"}}]}");
        else
            snprintf(text + used, sizeof text - used,
                     "%s{\"id\":\"" UUID(2) "\",\"attributes\":{\"title\":{\"ja-ro\":\"Shin\"},"
                     "\"altTitles\":[{\"ja\":\"x\"},{\"en\":\"A new kind of ADVENTURE\"}],"
                     "\"description\":{\"ja\":\"y\"},\"status\":null,\"year\":null}}", comma);
    }
    size_t used = strlen(text);
    snprintf(text + used, sizeof text - used, "],\"total\":%d}", total);
    return answer_text(text);
}

HttpAnswer http_fetch(Http *http, const char *url, const char *json, size_t limit,
                      bool (*stop)(void *context), void *context)
{
    static const char api[] = "https://api.mangadex.org";
    (void)http, (void)limit;
    CHECK(strncmp(url, "https://", 8) == 0);
    mutex_lock(&web.lock);
    bool down = web.down, closed = web.closed, more = web.more, slow = web.slow;
    bool completed = web.completed;
    int broken = web.broken_page;
    bool is_api = strncmp(url, api, sizeof api - 1) == 0;
    bool busy = is_api && web.busy > 0;
    web.busy -= busy;
    web.asked += is_api;
    mutex_unlock(&web.lock);
    if (down)
        return (HttpAnswer){0};
    if (closed)
        return answer(503, "<!doctype html>", 15);
    if (busy) {
        HttpAnswer a = answer(429, "", 0);
        a.wait = 1;
        return a;
    }
    if (strcmp(url, "https://api.mangadex.network/report") == 0) {
        CHECK(json && strstr(json, "\"url\":\"https://node.example/data/hash/"));
        mutex_lock(&web.lock);
        web.reports++;
        mutex_unlock(&web.lock);
        return answer_text("{}");
    }
    CHECK(!json);
    if (strncmp(url, "https://uploads.mangadex.org/covers/", 36) == 0) {
        for (bool wait = true; wait;) {
            if (stop(context))
                return (HttpAnswer){0};
            WEB(wait = web.covers == 0; web.covers -= web.covers > 0);
            if (wait)
                SLEEP_MS(1);
        }
        return page_picture(1);
    }
    const char *file = strstr(url, "node.example/data/hash/");
    if (file) {
        while (slow && !stop(context)) {
            SLEEP_MS(1);
            WEB(slow = web.slow);
        }
        int page = atoi(file + 23) - 1;
        if (stop(context))
            return (HttpAnswer){0};
        if (page == broken)
            return answer(page % 2 ? 404 : 200, "not a picture", 13);
        mutex_lock(&web.lock);
        web.pages++;
        mutex_unlock(&web.lock);
        return page_picture(page);
    }
    CHECK(is_api);
    const char *path = url + sizeof api - 1;
    static const char server[] = "/at-home/server/";
    if (strncmp(path, server, sizeof server - 1) == 0)
        return answer_text("{\"result\":\"ok\",\"baseUrl\":\"https:\\/\\/node.example\",\"chapter\":"
                           "{\"hash\":\"hash\",\"data\":[\"1-a.png\",\"2-b.png\",\"3-c.png\"]}}");
    static const char find[] = "/manga?limit=20&offset=";
    if (strncmp(path, find, sizeof find - 1) == 0)
        return find_answer(atoi(path + sizeof find - 1), strstr(path, "&title=") + 7);
    if (strncmp(path, "/manga?limit=100&contentRating", 30) == 0) {
        CHECK(strstr(path, "=pornographic&ids%5B%5D=0000000"));
        WEB(web.marks++);
        char text[1000];
        snprintf(text, sizeof text, "{\"data\":[");
        for (const char *ids = path; (ids = strstr(ids, "&ids%5B%5D="));) {
            size_t used = strlen(text);
            ids += 11;
            if (ids[7] != '9') // that one is unknown
                snprintf(text + used, sizeof text - used,
                         "%s{\"id\":\"%.36s\",\"attributes\":{%s\"latestUploadedChapter\":\"%s\"}}",
                         text[used - 1] == '}' ? "," : "", ids,
                         status_of(ids[7] - '0', completed), more ? "later" : "first");
        }
        strcat(text, "],\"total\":1}");
        return answer_text(text);
    }
    int id = atoi(path + 7);
    if (!strstr(path, "/feed?")) {
        // 1: a usual one; 2: every volume starts with chapter 1; 3: with a bad title; 4 and
        // 5: called the same, and one of them has other titles too.
        static const char *const titles[] = {"New \\u0041dventure", "Volumes", "../../bad/title",
                                             "Shingeki no Kyojin", "Shingeki no Kyojin"};
        static const char *const others[] = {
            "", "", "",
            "{\"en\":\"Attack on Titan\"},{\"ja\":\"\xE9\x80\xB2\xE6\x92\x83\"},{\"en\":\"\"}", ""};
        char text[1000];
        WEB(web.look_ups++);
        if (id < 1 || id > 5)
            return answer(404, "{}", 2);
        snprintf(text, sizeof text,
                 "{\"data\":{\"id\":\"x\",\"attributes\":{\"title\":{\"ja-ro\":\"no\",\"en\":\"%s\"},"
                 "\"altTitles\":[%s],%s\"latestUploadedChapter\":\"%s\","
                 "\"tags\":[{\"attributes\":{\"name\":"
                 "{\"en\":\"Isekai\"}}},{\"attributes\":{\"name\":{\"en\":\"Action\"}}}]},"
                 "\"relationships\":[{\"type\":\"author\"},{\"type\":\"cover_art\",\"attributes\":"
                 "{\"fileName\":\"c.png\"}}]}}",
                 titles[id - 1], others[id - 1], status_of(id, completed), more ? "later" : "first");
        return answer_text(text);
    }
    char *list = calloc(1, 20000);
    CHECK(list);
    if (id == 2) {
        print_chapter(list, 20000, 21, "\"1\"", "\"1\"", "null", "en", 3, "null");
        print_chapter(list, 20000, 22, "\"1\"", "\"2\"", "null", "en", 3, "null");
        print_chapter(list, 20000, 23, "\"2\"", "\"1\"", "\"Again\"", "en", 3, "null");
    } else {
        print_chapter(list, 20000, 11, "\"1\"", "\"1\"", "\"One\"", "en", 3, "null");
        print_chapter(list, 20000, 12, "\"1\"", "\"2\"", "\"\"", "en", 3, "null");
        print_chapter(list, 20000, 13, "\"2\"", "\"2.5\"", "null", "en", 3, "null");
        print_chapter(list, 20000, 14, "null", "\"10a\"", "\"Odd\"", "en", 3, "null");
        print_chapter(list, 20000, 15, "null", "\"3\"", "\"Uno\"", "es-la", 3, "null");
        print_chapter(list, 20000, 16, "null", "\"4\"", "null", "en", 0, "null");
        print_chapter(list, 20000, 17, "null", "\"5\"", "null", "en", 0, "\"https://x.example\"");
        if (more)
            print_chapter(list, 20000, 18, "null", "\"6\"", "\"New\"", "en", 3, "null");
    }
    char *text = malloc(21000);
    CHECK(text);
    snprintf(text, 21000, "{\"result\":\"ok\",\"data\":[%s],\"total\":8}", list);
    HttpAnswer a = answer_text(text);
    free(text);
    free(list);
    return a;
}

// ---------------------------------------------------------------- Helpers

enum { WIDTH = 900, HEIGHT = 700, FIRST_ROW = 267 }; // of the chapters, without a source
enum { SIDEBAR = 68 };
static uint32_t pixels[WIDTH * HEIGHT]; // without the sidebar
static uint32_t window[(WIDTH + SIDEBAR) * HEIGHT];
static DrawList list;
static int drawn; // frames

// Where the screen starts, right of the sidebar. The reader has none.
static int side(void)
{
    return book_update()->reading >= 0 ? 0 : SIDEBAR;
}

// Draws the last frame into `window` and `pixels`.
static void render(void)
{
    cpu_render(&list, window, list.width);
    for (int y = 0; y < HEIGHT; y++)
        memcpy(pixels + y * WIDTH, window + (y + 1) * list.width - WIDTH, WIDTH * sizeof *pixels);
}

// Renderers look at the pictures after the app has drawn, so those must still be there.
static void check_pages(const Book *book)
{
    for (int i = 0; i < list.count && book->reading >= 0; i++) {
        const Image *image = list.quads[i].kind == QUAD_IMAGE ? list.quads[i].image : NULL;
        bool found = !image;
        for (int k = 0; k < book->page_count && !found; k++)
            for (int part = 0; part < book->pages[k].part_count; part++)
                found = found || image == &book->pages[k].parts[part];
        CHECK(found);
    }
}

static void draw(void)
{
    const Book *book = book_update(); // stays the same one; asking later may change it
    pass_time(16000000);
    redraw_at = 0;
    drawn++;
    list.width = WIDTH + side();
    list.height = HEIGHT;
    list.scale = 1;
    list.count = 0;
    list.glyphs = NULL;
    app_draw(&list);
    check_pages(book);
}

// Draws until nothing moves and everything on screen is loaded. Only the last
// frame goes to `pixels`.
static Library *settle(void)
{
    for (int quiet = 0, i = 0; quiet < 3; i++) {
        CHECK(i < 60000); // slow machines take a while for hundreds of covers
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
        loading = loading || (book->title && !book->listed) ||
                  (book->reading >= 0 && !book->pages_listed);
        for (int k = 0; k < book->page_count; k++)
            loading = loading || book->pages[k].state == PAGE_LOADING;
        loading = loading || online_is_busy();
        for (int k = 0; k < book->chapter_count; k++)
            loading = loading || book->chapters[k].pages < 0;
        loading = loading || store_is_loading_recent();
        // The next look for new chapters is not worth waiting for.
        bool soon = redraw_at && redraw_at < plat_now_ns() + 60000000000u;
        quiet = news || redraw || soon || loading ? 0 : quiet + 1;
        if (!news && !redraw && !loading && soon && redraw_at > plat_now_ns())
            pass_time(redraw_at - plat_now_ns()); // sleeps
        if (!redraw)
            SLEEP_MS(1);
    }
    render();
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

// Positions are on the screen, without the sidebar.
static void point_at(float x, float y)
{
    app_event(&(Event){.type = EVENT_POINTER, .x = x + (float)side(), .y = y});
}

static void click_at(float x, float y)
{
    pass_time(1000000000); // not a double click
    x += (float)side();
    app_event(&(Event){.type = EVENT_CLICK, .x = x, .y = y});
    app_event(&(Event){.type = EVENT_RELEASE, .x = x, .y = y});
}

static void scroll(float amount, bool smooth, bool zoom)
{
    app_event(&(Event){.type = EVENT_SCROLL, .amount = amount, .smooth = smooth, .control = zoom});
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

static uint32_t pixel_of(const Picture *picture, int x, int y, int part_rows)
{
    return picture->parts[y / part_rows][y % part_rows * picture->width + x] & 0xFFFFFF;
}

static void test_webp(const char *folder)
{
    fs_make_dirs(folder);
    char *path = fs_join(folder, "1.jpg"); // the wrong extension does not matter
    Picture p;
    CHECK(fs_write(path, teal_webp, sizeof teal_webp - 1));
    CHECK(picture_load(path, (PictureWish){0}, &p));
    CHECK(p.width == 40 && p.height == 60 && p.part_count == 1);
    CHECK(near_color(pixel_of(&p, 0, 0, 60), 0x00C0C0));
    picture_free(&p);

    CHECK(fs_write(path, half_webp, sizeof half_webp - 1));
    CHECK(picture_load(path, (PictureWish){.part_rows = 50}, &p));
    CHECK(p.width == 40 && p.height == 60 && p.part_count == 2);
    CHECK(pixel_of(&p, 0, 0, 50) == 0xFFFFFF); // see-through becomes white
    CHECK(pixel_of(&p, 39, 59, 50) == 0xC00000);
    picture_free(&p);

    CHECK(fs_write(path, teal_webp, 40)); // cut off
    CHECK(!picture_load(path, (PictureWish){0}, &p) && !p.parts);
    free(path);
}

static bool wider_than_15(int w, int h)
{
    (void)h;
    return w > 15;
}

static bool wider_than_3(int w, int h)
{
    (void)h;
    return w > 3;
}

static bool wider_than_0(int w, int h)
{
    (void)h;
    return w > 0; // never happy
}

static void test_jpeg(void)
{
    static const struct {
        const unsigned char *file;
        size_t size;
        uint32_t above, below;
    } files[] = {
        {usual_jpeg, sizeof usual_jpeg, 0xC08000, 0x0040C0},
        {progressive_jpeg, sizeof progressive_jpeg, 0xC08000, 0x0040C0},
        {gray_jpeg, sizeof gray_jpeg, 0x858585, 0x3B3B3B},
        {arithmetic_jpeg, sizeof arithmetic_jpeg, 0xC08000, 0x0040C0},
        {rgb_jpeg, sizeof rgb_jpeg, 0xC08000, 0x0040C0},
        {inks_jpeg, sizeof inks_jpeg, 0xC08000, 0x0040C0},
    };
    static const struct {
        PictureWish wish;
        int w, h, parts;
    } wishes[] = {
        {{NULL, 0}, 40, 60, 1},          {{NULL, 16}, 40, 60, 4}, {{NULL, 60}, 40, 60, 1},
        {{wider_than_15, 0}, 10, 15, 1}, {{wider_than_15, 4}, 10, 15, 4},
        {{wider_than_3, 3}, 2, 4, 2}, // more than the decoder can do on its own
        {{wider_than_0, 0}, 1, 1, 1},
    };
    Picture p;
    for (size_t i = 0; i < sizeof files / sizeof *files; i++) {
        for (size_t k = 0; k < sizeof wishes / sizeof *wishes; k++) {
            CHECK(picture_decode(files[i].file, files[i].size, wishes[k].wish, &p));
            CHECK(p.width == wishes[k].w && p.height == wishes[k].h);
            CHECK(p.part_count == wishes[k].parts);
            int rows = wishes[k].wish.part_rows ? wishes[k].wish.part_rows : p.height;
            CHECK(p.height == 1 || near_color(pixel_of(&p, 0, 0, rows), files[i].above));
            CHECK(p.height == 1 ||
                  near_color(pixel_of(&p, p.width - 1, p.height - 1, rows), files[i].below));
            picture_free(&p);
        }
        // Damaged in any way, it is shown or not, but nothing else happens.
        unsigned char *copy = malloc(files[i].size);
        CHECK(copy);
        for (size_t k = 0; k < files[i].size * 2; k++) {
            memcpy(copy, files[i].file, files[i].size);
            copy[k / 2] ^= k % 2 ? 0x81 : 0x10;
            if (picture_decode(copy, files[i].size, wishes[k % 7].wish, &p))
                picture_free(&p);
            CHECK(!p.parts);
        }
        free(copy);
        for (size_t k = 0; k < files[i].size; k++) { // cut off; without a byte too many behind
            copy = malloc(k + !k);
            CHECK(copy);
            memcpy(copy, files[i].file, k);
            if (picture_decode(copy, k, (PictureWish){0}, &p))
                picture_free(&p);
            CHECK(!p.parts);
            free(copy);
        }
    }

    // The last scan over and over, before the two bytes at the end.
    size_t size = sizeof progressive_jpeg, start = size - 2;
    while (progressive_jpeg[start] != 0xFF || progressive_jpeg[start + 1] != 0xDA)
        start--;
    size_t scan = size - 2 - start;
    unsigned char *many = malloc(size + 200 * scan);
    CHECK(many);
    memcpy(many, progressive_jpeg, size);
    for (int count = 0; count <= 200; count += 20) {
        for (int i = 0; i < count; i++)
            memcpy(many + size - 2 + (size_t)i * scan, progressive_jpeg + start, scan);
        memcpy(many + size - 2 + (size_t)count * scan, "\xFF\xD9", 2);
        bool shown = picture_decode(many, size + (size_t)count * scan, (PictureWish){0}, &p);
        CHECK(shown == (count < 100));
        picture_free(&p);
    }
    free(many);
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

static void test_offers(void)
{
    static const struct {
        const char *name;
        double number;
    } names[] = {
        {"Chapter 12", 12}, {"Chapter 12.5", 12.5}, {"012", 12}, {"Vol. 2 Ch. 7 - 100 men", 7},
        {"Vol.03 Ch.010.5", 10.5}, {"Volume 3", -1}, {"Oneshot", -1}, {"", -1}, {"S2 - 14", 14},
        {"5 - The end", 5}, {"Episode_9", 9}, {"c001", 1}, {"3.", 3}, {"v2 c", -1},
        {"99999999999999999999999999999999999999999999999999", 1e31}, {"Ch", -1}, {"-1", 1},
        {"Title v01 (2019) (Digital)", -1}, {"Title 005 (2019) (Team 9).cbz", 5},
        {"[Team 9] c12.5.cbz", 12.5}, {"Chapter (5)", 5}, {"Ch. #7", 7}, {") 4 (", 4},
    };
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) {
        if (chapter_number(names[i].name) != names[i].number) {
            fprintf(stderr, "wrong number: %s\n", names[i].name);
            CHECK(false);
        }
    }
    // The folder made for a chapter is found again as that chapter.
    for (int i = 0; i < 3000; i++) {
        Offer offer = {.title = "", .number = i / 10.0, .volume = -1};
        char *folder = offer_folder(&offer);
        CHECK(chapter_number(folder) == offer.number);
        free(folder);
    }
    static const char *const titles[][2] = {
        {"Side: a/b?", "Side_ a_b_"}, {"..", "Oneshot"}, {"../x", "_._x"}, {"", "Oneshot"},
        {"End. ", "End"}, {" ", "Oneshot"},
    };
    for (size_t i = 0; i < sizeof titles / sizeof *titles; i++) {
        char *folder = offer_folder(&(Offer){.title = titles[i][0], .number = -1, .volume = -1});
        CHECK(strcmp(folder, titles[i][1]) == 0);
        free(folder);
    }
    CHECK(strcmp(language_name("en"), "English") == 0 && strcmp(language_name("xx"), "xx") == 0);
    for (int i = 1; i < language_count; i++)
        CHECK(strcmp(languages[i - 1].name, languages[i].name) < 0 &&
              strlen(languages[i].code) < sizeof settings_get()->language);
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
    CHECK(saved("view dual\ndirection left-to-right\nscrolling steps\nchapters first-first\n"
                "pages limited\nupdates off\nnew-chapters tell\nlanguage en\nerotica hide\n"));
    CHECK(color_at(left, y, RED) && color_at(right, y, GREEN));
    CHECK(color_at(x - 2, y, RED) && color_at(x + 1, y, GREEN)); // no gap

    // The list of shortcuts is on top, and gets the keys and clicks.
    press(KEY_HELP);
    settle();
    CHECK(color_at(x, y - 200, 0x1F1F24) && !color_at(left - 100, y, RED));
    press(KEY_RIGHT);
    scroll(500, false, false);
    settle();
    CHECK(color_at(x, y - 200, 0x1F1F24));
    press(KEY_HELP);
    settle();
    CHECK(color_at(left, y, RED) && color_at(right, y, GREEN));
    press(KEY_HELP);
    press(KEY_BACK);
    settle();
    CHECK(book->reading == 0 && color_at(left, y, RED) && color_at(right, y, GREEN));
    press(KEY_HELP);
    settle();
    click_at(right, y);
    settle();
    CHECK(color_at(left, y, RED) && color_at(right, y, GREEN));
    press(KEY_HELP);
    settle();
    click_at(30, 20); // the button to go back is there, but not for now
    settle();
    CHECK(book->reading == 0 && color_at(left, y, RED));
    app_event(&(Event){.type = EVENT_POINTER_LEFT});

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
    CHECK(saved("view dual\ndirection right-to-left\nscrolling steps\nchapters first-first\n"
                "pages limited\nupdates off\nnew-chapters tell\nlanguage en\nerotica hide\n"));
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
    point_at(WIDTH - 80, 20);
    draw();
    click_at(WIDTH - 80, 20);
    draw();
    app_event(&(Event){.type = EVENT_POINTER_LEFT}); // or the buttons would stay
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
    pass_time(1000000000);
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
    // It also goes back to showing all of it.
    for (int i = 0; i < 4; i++)
        press(KEY_ZOOM_IN);
    settle();
    CHECK(color_at(60, y, GREEN));
    press(KEY_3);
    settle();
    CHECK(color_at(60, y, GREEN) && !color_at(40, y, GREEN));
    for (int i = 0; i < 4; i++)
        press(KEY_ZOOM_IN);
    settle();
    CHECK(color_at(10, y, GREEN));
    press(KEY_1);
    settle();
    CHECK(color_at(x, y, GREEN) && !color_at(60, y, GREEN));
    press(KEY_D);
    settle();
    CHECK(saved("view single\ndirection left-to-right\nscrolling steps\nchapters first-first\n"
                "pages limited\nupdates off\nnew-chapters tell\nlanguage en\nerotica hide\n"));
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
    pass_time(2000000000);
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
    point_at(WIDTH - 60, FIRST_ROW);
    draw();
    click_at(WIDTH - 60, FIRST_ROW);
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
    sqlite3_busy_timeout(db, 10000); // the app may be busy with it
    CHECK(sqlite3_prepare_v2(db, sql, -1, &query, NULL) == SQLITE_OK);
    int answer = sqlite3_step(query) == SQLITE_ROW ? sqlite3_column_int(query, 0) : -1;
    sqlite3_finalize(query);
    sqlite3_close(db);
    free(path);
    free(folder);
    return answer;
}

// The database as the first version of the program made it.
static void write_old_database(const char *books)
{
    ask("CREATE TABLE library(id INTEGER PRIMARY KEY, path TEXT NOT NULL UNIQUE)");
    ask("CREATE TABLE manga(id INTEGER PRIMARY KEY,"
        " library INTEGER NOT NULL REFERENCES library ON DELETE CASCADE,"
        " name TEXT NOT NULL, UNIQUE(library, name))");
    ask("CREATE TABLE chapter(id INTEGER PRIMARY KEY,"
        " manga INTEGER NOT NULL REFERENCES manga ON DELETE CASCADE, name TEXT NOT NULL,"
        " page INTEGER NOT NULL DEFAULT 0, place REAL NOT NULL DEFAULT 0,"
        " read INTEGER NOT NULL DEFAULT 0, last_read INTEGER NOT NULL DEFAULT 0,"
        " UNIQUE(manga, name))");
    ask("CREATE TABLE history(chapter INTEGER NOT NULL REFERENCES chapter ON DELETE CASCADE,"
        " started INTEGER NOT NULL, ended INTEGER NOT NULL,"
        " PRIMARY KEY(chapter, started)) WITHOUT ROWID");
    char sql[400], *full = fs_absolute(books);
    snprintf(sql, sizeof sql, "INSERT INTO library VALUES(1, '%s')", full);
    ask(sql);
    free(full);
    ask("INSERT INTO manga VALUES(1, 1, 'B 2')");
    ask("INSERT INTO chapter VALUES(1, 1, 'Chapter 1', 1, 0.0, 0, 1234)");
    ask("INSERT INTO chapter VALUES(2, 1, 'Chapter 2', 0, 0.0, 1, 1000)");
    ask("INSERT INTO history VALUES(1, 1200, 1234)");
    ask("PRAGMA user_version = 1");
}

static Chapter *chapter_called(const char *title)
{
    Book *book = book_update();
    for (int i = 0; i < book->chapter_count; i++)
        if (strcmp(book->chapters[i].title, title) == 0)
            return &book->chapters[i];
    return NULL;
}

static const char *site_of(const Chapter *chapter)
{
    return chapter && chapter->offer ? book_update()->stored.sources[chapter->offer->source].site
                                     : "";
}

static void pick(Key menu, Key move, int times)
{
    press(menu);
    draw();
    CHECK(ui_menu_is_open());
    for (int i = 0; i < times; i++)
        press(move);
    press(KEY_ENTER);
    settle();
    CHECK(!ui_menu_is_open());
}

// Two sites that both have the manga "B 2", which is on disk with chapters 1 and 2.
static void test_sources(void)
{
    Book *book = book_update();
    press(KEY_HOME);
    settle();
    app_show_manga("B 2");
    settle();
    CHECK(book->stored.source_count == 0 && book->source == -1 && book->chapter_count == 2);
    press(KEY_S); // nothing to choose from, so it looks for a source
    CHECK(!ui_menu_is_open() && typing);
    press(KEY_BACK);
    settle();
    CHECK(book->title && !typing);
    // From the old database.
    CHECK(book->chapters[0].progress.page == 1 && book->chapters[0].progress.last_read == 1234);
    CHECK(book->chapters[1].progress.read);

    static const SiteChapter first[] = {
        {"a/1", "Start", "Team A", "en", 1, -1},   {"a/2", "", "Team A", "en", 2, -1},
        {"a/3", "Three", "Team A", "en", 3, -1},   {"a/3b", "Three", "Team B", "en", 3, -1},
        {"a/3.5", "Half", "", "en", 3.5, -1},      {"a/x", "Extra", "", "en", -1, -1},
        {"a/1s", "Uno", "", "es", 1, -1},          {"a/9s", "Nueve", "", "es", 9, -1},
    };
    static const SiteChapter second[] = {
        {"b/3", "The third", "", "en", 3, -1},
        {"b/4", "Four", "", "en", 4, -1},
        {"b/x", "Extra", "", "en", -1, -1},
        {"b/9", "Nueve", "", "es", 9, -1},
    };
    static const char *const tags_a[] = {"Romance", "Action", "Comedy"};
    static const char *const tags_b[] = {"action", "Drama"};
    SiteManga a = {"Site A", "https://a.example/b2", tags_a, 3, first, 8, NULL, 0, NULL, {0}};
    SiteManga other = {"Site B", "https://b.example/b2", tags_b, 2, second, 4, NULL, 0, NULL, {0}};
    store_sync("B 2", &a, false);
    store_sync("B 2", &other, false);
    press(KEY_F5);
    settle();

    // Tags of both, each once.
    CHECK(book->stored.tag_count == 4 && strcmp(book->stored.tags[0], "Action") == 0 &&
          strcmp(book->stored.tags[3], "Romance") == 0);
    // The folders are still there, in between what the sites have.
    CHECK(book->stored.source_count == 2 && book->source == 0);
    CHECK(book->chapter_count == 6);
    static const char *const titles[] = {"Chapter 1", "Chapter 2", "Chapter 3: Three",
                                         "Chapter 3.5: Half", "Chapter 4: Four", "Extra"};
    for (int i = 0; i < 6; i++) {
        CHECK(strcmp(book->chapters[i].title, titles[i]) == 0);
        CHECK((book->chapters[i].path != NULL) == (i < 2));
    }
    CHECK(!book->chapters[0].offer && book->chapters[0].offer_count == 1); // not from a site
    CHECK(book->chapters[0].progress.page == 1 && book->chapters[1].progress.read);
    CHECK(book->chapters[2].offer_count == 3);
    CHECK(strcmp(site_of(&book->chapters[2]), "Site A") == 0);
    CHECK(strcmp(book->chapters[2].offer->team, "Team A") == 0);
    CHECK(strcmp(site_of(chapter_called("Chapter 4: Four")), "Site B") == 0); // fills the gap

    // The other way around, the one without a number stays last. What is read next does not
    // change.
    bool started;
    int next = book_next(book, &started);
    press(KEY_O);
    settle();
    CHECK(settings_get()->last_first && book_next(book, &started) == next);
    CHECK(strcmp(book->chapters[0].title, "Chapter 1") == 0);
    press(KEY_HOME);
    press(KEY_R); // chapter 4
    settle();
    CHECK(chapter_called("Chapter 4: Four")->progress.read);
    press(KEY_R);
    press(KEY_END);
    press(KEY_R);
    settle();
    CHECK(chapter_called("Extra")->progress.read && !chapter_called("Chapter 4: Four")->progress.read);
    press(KEY_R);
    press(KEY_UP);
    press(KEY_ENTER);
    settle();
    CHECK(book->reading == 0);
    press(KEY_BACK); // selects the chapter that was read
    settle();
    press(KEY_UP);
    press(KEY_O);
    press(KEY_ENTER);
    settle();
    CHECK(!settings_get()->last_first && book->reading == 1);
    press(KEY_BACK);
    settle();
    click_at(850, 261);
    settle();
    CHECK(settings_get()->last_first && book->reading < 0);
    click_at(850, 261);
    settle();
    CHECK(!settings_get()->last_first);

    // The other site first, where it has the chapter.
    pick(KEY_S, KEY_DOWN, 1);
    CHECK(book->source == 1 && book->chapter_count == 6);
    CHECK(strcmp(site_of(chapter_called("Chapter 3: The third")), "Site B") == 0);
    CHECK(strcmp(site_of(chapter_called("Chapter 3.5: Half")), "Site A") == 0);
    CHECK(strcmp(site_of(chapter_called("Extra")), "Site B") == 0);

    // One chapter from elsewhere, chosen with the pointer: its button, then the
    // third entry, which is Team A.
    const float row_y = 76 + 74 + 38 + 48 + 46 + 2 * 46 + 23, button_x = 690;
    point_at(button_x, row_y);
    draw();
    click_at(button_x, row_y);
    draw();
    CHECK(ui_menu_is_open() && book->reading == -1);
    const float item_y = row_y + 17 + 4 + 6 + 2 * 34 + 17;
    point_at(button_x, item_y);
    draw();
    click_at(button_x, item_y);
    settle();
    CHECK(!ui_menu_is_open() && book->reading == -1);
    CHECK(strcmp(site_of(chapter_called("Chapter 3: Three")), "Site A") == 0);
    // A click next to a menu only closes it.
    press(KEY_L);
    draw();
    click_at(850, row_y - 88);
    settle();
    CHECK(!ui_menu_is_open() && book->reading == -1);
    press(KEY_L);
    draw();
    press(KEY_BACK);
    settle();
    CHECK(!ui_menu_is_open() && book->title);

    // All of that is remembered.
    press(KEY_F5);
    settle();
    CHECK(book->source == 1 && strcmp(site_of(chapter_called("Chapter 3: Three")), "Site A") == 0);
    CHECK(chapter_called("Chapter 3: Three")->offers[1] == chapter_called("Chapter 3: Three")->offer);

    // Another language, for this manga only.
    CHECK(book->stored.language_count == 2 && book->stored.languages[0].chapters == 6 &&
          book->stored.languages[1].chapters == 2);
    pick(KEY_L, KEY_END, 1);
    CHECK(strcmp(book->language, "es") == 0 && strcmp(settings_get()->language, "en") == 0);
    CHECK(book->chapter_count == 3 && chapter_called("Chapter 9: Nueve"));
    CHECK(strcmp(site_of(chapter_called("Chapter 9: Nueve")), "Site B") == 0);
    press(KEY_F5);
    settle();
    CHECK(book->chapter_count == 3 && strcmp(book->language, "es") == 0);
    pick(KEY_L, KEY_HOME, 1);
    CHECK(book->chapter_count == 6 && strcmp(book->language, "en") == 0);

    // Chapters that are not there cannot be read, and are not skipped either.
    press(KEY_END);
    press(KEY_ENTER);
    settle();
    CHECK(book->reading == -1);
    book_mark(2, true);
    CHECK(book->chapters[2].progress.read);
    press(KEY_HOME);
    press(KEY_DOWN);
    press(KEY_ENTER);
    settle();
    CHECK(book->reading == 1);
    press(KEY_RIGHT);
    settle();
    CHECK(book->reading == 1);
    press(KEY_BACK);
    settle();

    // Site A no longer lists chapter 3, renames another, and loses a tag.
    static const SiteChapter later[] = {
        {"a/1", "Start", "Team A", "en", 1, -1},
        {"a/3.5", "Half way", "", "en", 3.5, -1},
    };
    store_downloaded("B 2", "Chapter 2", book->stored.offers[1].id);
    store_sync("B 2", &(SiteManga){"Site A", "https://a.example/b2", tags_a, 1, later, 2, NULL, 0, NULL, {0}},
               true);
    press(KEY_F5);
    settle();
    CHECK(book->stored.tag_count == 3 && book->stored.source_count == 2);
    CHECK(strcmp(site_of(chapter_called("Chapter 3: The third")), "Site B") == 0);
    CHECK(chapter_called("Chapter 3: The third")->progress.read);
    CHECK(chapter_called("Chapter 3.5: Half way"));
    // What was downloaded keeps its source all the same.
    CHECK(strcmp(site_of(&book->chapters[1]), "Site A") == 0 && book->chapters[1].path);

    // Back again: so is the user's choice.
    store_sync("B 2", &a, false);
    press(KEY_F5);
    settle();
    CHECK(strcmp(site_of(chapter_called("Chapter 3: Three")), "Site A") == 0);
    press(KEY_BACK);
    settle();

    // The usual language, for manga without their own.
    press(KEY_L);
    draw();
    while (strcmp(settings_get()->language, "es") != 0) {
        CHECK(ui_menu_is_open());
        press(KEY_DOWN);
        press(KEY_ENTER);
        draw();
        press(KEY_L);
        draw();
    }
    press(KEY_BACK);
    settle();
    app_show_manga("B 2");
    settle();
    CHECK(book->chapter_count == 3 && !book->stored.language[0]);
    press(KEY_BACK);
    settings_set((Settings){.no_updates = true});
    settle();
    CHECK(strcmp(settings_get()->language, "en") == 0);

    CHECK(ask("SELECT count(*) FROM pragma_foreign_key_check") == 0);
    CHECK(ask("SELECT count(*) FROM offer") == 12);
    CHECK(ask("PRAGMA user_version") == 10);
}

static void test_json(void)
{
    char text[] = " {\"a\" : [1, -2.5e1 ,\"x\\u00e9\\ud83d\\ude00\\n\"], \"b\":{\"c\":true}, \"d\":7 , "
                  "\"e\":null,\"z\":\"\\u0000\\ud800\"} ";
    JsonDoc doc = json_parse(text);
    CHECK(doc.root);
    const Json *a = json_get(doc.root, "a");
    CHECK(json_number(a->first) == 1 && json_number(a->first->next) == -25);
    CHECK(strcmp(json_text(a->first->next->next), "x\xC3\xA9\xF0\x9F\x98\x80\n") == 0);
    CHECK(json_true(json_get(json_get(doc.root, "b"), "c")) && !json_true(json_get(NULL, "c")));
    CHECK(json_number(json_get(doc.root, "d")) == 7);
    CHECK(json_get(doc.root, "e")->type == JSON_NULL && !json_get(doc.root, "f"));
    CHECK(strcmp(json_text(json_get(doc.root, "z")), "\xEF\xBF\xBD\xEF\xBF\xBD") == 0);
    json_free(&doc);
    static const char *const bad[] = {"", "{", "[1,]", "{\"a\"}", "\"", "\"\\u12", "[1 2]", "tru",
                                      "{} x", "\"\\q\"", "-", "{\"a\":1,}", "]", "[\"a\":1]", "\"\\",
                                      "{\"a\""};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        char *copy = malloc(strlen(bad[i]) + 1); // exactly, to notice reading on
        CHECK(copy);
        strcpy(copy, bad[i]);
        doc = json_parse(copy);
        CHECK(!doc.root);
        json_free(&doc);
        free(copy);
    }
    char deep[2001] = "";
    memset(deep, '[', 2000);
    doc = json_parse(deep);
    CHECK(!doc.root);
    json_free(&doc);
}

static int counted_asks(void)
{
    mutex_lock(&font_lock);
    int result = font_asks;
    mutex_unlock(&font_lock);
    return result;
}

static int counted(const int *number)
{
    mutex_lock(&web.lock);
    int result = *number;
    mutex_unlock(&web.lock);
    return result;
}

static void paste(const char *text)
{
    app_event(&(Event){.type = EVENT_PASTE, .text = text});
}

// Draws until the condition holds.
#define WAIT_FOR(condition)                                                               \
    for (int tries = 0; !(condition); tries++) {                                          \
        CHECK(tries < 20000);                                                             \
        draw();                                                                           \
        SLEEP_MS(1);                                                                      \
    }

static bool exists(const char *folder, const char *name)
{
    uint64_t size, modified;
    return fs_stat(inside(folder, name), &size, &modified);
}

static void type(const char *text)
{
    CHECK(typing);
    app_event(&(Event){.type = EVENT_TEXT, .text = text});
}

static void key_to(TextBox *box, Key key, bool control)
{
    textbox_event(box, &(Event){.type = EVENT_KEY, .key = key, .control = control});
}

static void test_textbox(void)
{
    TextBox box = {0};
    const Event e = {.type = EVENT_TEXT, .text = "\xC3\xA9"}; // two bytes
    CHECK(textbox_event(&box, &e) && textbox_event(&box, &e));
    key_to(&box, KEY_LEFT, false);
    CHECK(box.cursor == 2);
    CHECK(textbox_event(&box, &(Event){.type = EVENT_TEXT, .text = "x"}));
    CHECK(strcmp(box.text, "\xC3\xA9x\xC3\xA9") == 0 && box.cursor == 3);
    key_to(&box, KEY_DELETE, false);
    key_to(&box, KEY_DELETE, false); // nothing is left there
    key_to(&box, KEY_BACKSPACE, false);
    CHECK(strcmp(box.text, "\xC3\xA9") == 0 && box.cursor == 2);
    key_to(&box, KEY_HOME, false);
    key_to(&box, KEY_BACKSPACE, false);
    CHECK(strcmp(box.text, "\xC3\xA9") == 0 && box.cursor == 0);

    // Pasting: one line, without the space around it.
    textbox_set(&box, "");
    textbox_event(&box, &(Event){.type = EVENT_PASTE, .text = "\n one  two\nthree\r\n"});
    CHECK(strcmp(box.text, "one  two three") == 0);
    key_to(&box, KEY_BACKSPACE, true);
    CHECK(strcmp(box.text, "one  two ") == 0);
    key_to(&box, KEY_LEFT, true);
    CHECK(box.cursor == 5);
    key_to(&box, KEY_LEFT, true);
    CHECK(box.cursor == 0);
    key_to(&box, KEY_RIGHT, true);
    CHECK(box.cursor == 5);
    key_to(&box, KEY_A, true); // typing replaces everything
    CHECK(box.all);
    textbox_event(&box, &(Event){.type = EVENT_TEXT, .text = "z"});
    CHECK(strcmp(box.text, "z") == 0 && !box.all && box.cursor == 1);
    key_to(&box, KEY_A, true);
    key_to(&box, KEY_BACKSPACE, false);
    CHECK(!box.text[0] && !textbox_event(&box, &(Event){.type = EVENT_KEY, .key = KEY_UP}));

    // More than there is room for ends with a whole letter.
    for (int i = 0; i < 300; i++)
        textbox_event(&box, &e);
    CHECK(strlen(box.text) == 254 && box.cursor == 254);
    char large[1000];
    for (int i = 0; i < 999; i++)
        large[i] = "\xE9\x80\xB2"[i % 3];
    large[999] = 0;
    textbox_set(&box, large);
    CHECK(strlen(box.text) == 255);
    for (int width = 1; width < 300; width += 37) { // whatever the size and the place
        list.count = 0;
        list.scale = 1;
        key_to(&box, width % 2 ? KEY_HOME : KEY_END, false);
        textbox_draw(&list, &box, width % 2 ? ICON_SEARCH : ICON_NONE, "hint", 0, 0, (float)width, 44);
    }
}

// The font for icons only has those that are used, so one is easily forgotten.
static void test_icons(void)
{
    static const Icon icons[] = {
        ICON_LIBRARY, ICON_SEARCH, ICON_TAGS, ICON_SETTINGS, ICON_BACK, ICON_UP, ICON_DOWN, ICON_OPEN,
        ICON_DELETE, ICON_DOWNLOAD, ICON_CHECK, ICON_CLOSE, ICON_LINK, ICON_PLAY, ICON_HELP,
        ICON_SHOWN, ICON_HIDDEN, ICON_SINGLE, ICON_DUAL, ICON_STRIP, ICON_FOLDER, ICON_ADD};
    list.scale = 1;
    list.width = list.height = 100;
    for (int i = 0; i < (int)(sizeof icons / sizeof *icons); i++) {
        list.count = 0;
        icon_draw(&list, icons[i], 0, 0, 20, 0xFF000000);
        CHECK(list.count == 1); // what the font lacks is a gap at first
    }
    list.count = 0;
    icon_draw(&list, ICON_NONE, 0, 0, 20, 0);
    CHECK(list.count == 0);
    icon_draw(&list, ICON_SEARCH, 10, 10, 20, 0xFF000000);
    CHECK(list.count == 1 && list.quads[0].x >= 10 && list.quads[0].y >= 10 &&
          list.quads[0].x + list.quads[0].w <= 30 && list.quads[0].y + list.quads[0].h <= 30);
    CHECK(heading_width("Library", 30) > 0 && heading_width("Library", 30) != text_width("Library", 30));
}

static void test_words(void)
{
    CHECK(contains_words("Attack on Titan", "titan  ATT") && !contains_words("Attack", "attacks"));
    CHECK(contains_words("aab", "ab") && contains_words("x", " ") && !contains_words("", "x"));
    Pool *pool = NULL;
    CHECK(strcmp(encode_words(&pool, "a b&c=\xC3\xA9"), "a%20b%26c%3D%C3%A9") == 0);
    pool_free(pool);
    static const char *const texts[][2] = {
        {"", ""}, {" \n\n ", ""}, {"[a](b) [c] [d", "a c d"}, {"[a](b", "a(b"},
        {"one two three four five", "one two three..."}, {"\xE9\x80\xB2\xE9\x80\xB2\xE9\x80\xB2"
         "\xE9\x80\xB2\xE9\x80\xB2\xE9\x80\xB2", "\xE9\x80\xB2\xE9\x80\xB2\xE9\x80\xB2"
         "\xE9\x80\xB2\xE9\x80\xB2..."}};
    for (size_t i = 0; i < sizeof texts / sizeof *texts; i++) {
        char text[100];
        strcpy(text, texts[i][0]);
        make_paragraph(text, 16);
        CHECK(strcmp(text, texts[i][1]) == 0);
    }
    CHECK(text_fit("one two three", 14, 1e6f, true) == 13 && text_fit("a\nb", 14, 99, true) == 1);
    CHECK(text_fit("one two three", 14, text_width("one two t", 14), true) == 7);
    CHECK(text_fit("one", 14, 1, true) == 0 && text_fit("one two", 14, 1e6f, false) == 7);
}

// Draws a text on its own, as one frame.
static void draw_text(const char *text)
{
    list.width = WIDTH;
    list.height = HEIGHT;
    list.scale = 1;
    list.count = 0;
    list.background = 0;
    text_begin_frame();
    text_draw(&list, text, 10, 100, 40, 0xFFFFFFFF, 0);
    render();
}

#define DRAW_UNTIL(text, condition)                                                            \
    for (int tries = 0; draw_text(text), !(condition); tries++) {                              \
        CHECK(tries < 10000);                                                                  \
        SLEEP_MS(1);                                                                           \
    }

static void test_fonts(void)
{
#define SHIN "\xE9\x80\xB2"
    mutex_lock(&font_lock);
    font_blocked = true;
    mutex_unlock(&font_lock);
    CHECK(text_is_known(SHIN)); // as far as we know
    for (int i = 0; i < 20; i++) {
        draw_text("a" SHIN);
        CHECK(list.count == 1 && text_width("a" SHIN, 40) == text_width("a", 40) + 40); // a gap
    }
    mutex_lock(&wake_lock);
    woken = false;
    mutex_unlock(&wake_lock);
    mutex_lock(&font_lock);
    font_blocked = false;
    mutex_unlock(&font_lock);
    DRAW_UNTIL("a" SHIN, list.count == 2)
    mutex_lock(&wake_lock);
    CHECK(woken); // or nobody would draw it
    mutex_unlock(&wake_lock);
    CHECK(text_is_known(SHIN));

    // Punctuation has a stand-in; what no font has gets a box, and is not asked for again.
    CHECK(text_is_known("Bakuman\xE3\x80\x82 \xEF\xBC\xA1"));
    DRAW_UNTIL("\xE2\x98\x83", !text_is_known("\xE2\x98\x83")) // U+2603
    CHECK(list.count == 1);
    int asks = counted_asks();
    for (int i = 0; i < 50; i++) {
        draw_text("\xE2\x98\x83" SHIN);
        SLEEP_MS(1);
    }
    CHECK(counted_asks() == asks && list.count == 2);

    // More letters than fit: there is one more frame, and then all of them are there.
    list.width = list.height = 5000;
    for (int round = 0; round < 3; round++)
        for (int step = 0; step < 2; step++) {
            redraw = false;
            text_begin_frame();
            list.count = 0;
            for (int size = 20; size < 110; size++)
                text_draw(&list, "abcdefghijklmnopqrstuvwxyz", 0, 200, (float)size, 0xFFFFFFFF, 0);
        }
    CHECK(!redraw && list.count == 90 * 26 && list.glyphs->size > 1024);
    draw_text("a" SHIN);
    CHECK(list.count == 2 && on_screen(0xFFFFFF));

    // Lines of Japanese end anywhere, but not before a full stop.
    const char *line = SHIN SHIN SHIN "\xE3\x80\x82" SHIN;
    float three = text_width(SHIN SHIN SHIN, 40);
    CHECK(text_fit(line, 40, three + 1, true) == 6);
    CHECK(text_fit("ab " SHIN SHIN, 40, text_width("ab " SHIN, 40) + 1, true) == 6);
    CHECK(text_fit("ab " SHIN SHIN, 40, text_width("ab ", 40) + 1, true) == 3);
}

// Starts and ends in the library, which has nothing that is on the site.
static void test_search(const char *books)
{
    Book *book = book_update();
    CHECK(!typing);
    press(KEY_F);
    press(KEY_BACKSPACE); // what was typed before, all of which is selected
    settle();
    const Search *search = search_update();
    const int before = counted(&web.searches);
    CHECK(typing && search->state == SEARCH_NONE);

    // One letter is only looked for in the library; more, once there is a pause.
    type("b");
    settle();
    CHECK(counted(&web.searches) == before);
    press(KEY_DOWN);
    press(KEY_ENTER); // the first match
    settle();
    CHECK(book->title && strcmp(book->title, "A book") == 0 && !typing);
    press(KEY_BACK); // back to the search, with everything selected
    settle();
    CHECK(!book->title && typing);
    type("n");
    draw();
    type("ew");
    draw();
    type(" adv");
    CHECK(counted(&web.searches) == before);
    WAIT_FOR(search->state == SEARCH_DONE)
    CHECK(counted(&web.searches) == before + 1 && search->count == 2 && !search->more);
    const FoundEntry *a = &search->results[0].about, *b = &search->results[1].about;
    CHECK(strcmp(a->title, "New Adventure") == 0 && strcmp(a->url, LINK(1)) == 0);
    CHECK(!a->other_title[0] && strcmp(a->authors, "Ann, Bob (Circle)") == 0);
    CHECK(strcmp(a->about, "A bold tale.") == 0 && strcmp(a->status, "On hiatus") == 0);
    CHECK(a->year == 1999 && a->in_language && strstr(a->cover, ".256.jpg"));
    CHECK(strcmp(b->title, "Shin") == 0 && !b->in_language && !b->cover && b->year == 0);
    CHECK(strcmp(b->other_title, "A new kind of ADVENTURE") == 0 && !b->about[0]);
    WAIT_FOR(search->results[0].cover.width)
    settle();
    CHECK(on_screen(0x00C000)); // the cover
    image_free(&search->results[0].cover); // as if the GPU had it, and then lost it
    search->results[0].cover.texture = 1;
    app_pictures_lost();
    while (image_next_dead_texture()) {}
    CHECK(!search->results[0].cover.width);
    WAIT_FOR(search->results[0].cover.width)
    settle();
    CHECK(on_screen(0x00C000));

    // The switch looks for the same once more.
    CHECK(!counted(&web.erotica) && !settings_get()->erotica);
    click_at(840, 44);
    WAIT_FOR(counted(&web.searches) == before + 2)
    WAIT_FOR(search->state == SEARCH_DONE)
    CHECK(counted(&web.erotica) && settings_get()->erotica && search->count == 2);
    click_at(840, 44);
    WAIT_FOR(counted(&web.searches) == before + 3)
    WAIT_FOR(search->state == SEARCH_DONE)
    CHECK(!counted(&web.erotica) && !settings_get()->erotica);
    settle();

    // The same words again ask nobody.
    press(KEY_BACKSPACE);
    draw();
    type("v");
    settle();
    CHECK(counted(&web.searches) == before + 3);

    // Adding needs the button, or Enter. Then it opens.
    press(KEY_ENTER); // nothing is selected
    press(KEY_DOWN);
    settle();
    CHECK(!exists(books, "New Adventure"));
    press(KEY_ENTER);
    draw();
    CHECK(download_is_asking(LINK(1)));
    WAIT_FOR(book->title)
    settle();
    CHECK(strcmp(book->title, "New Adventure") == 0 && book->chapter_count == 5);
    // With the source that was linked to this name before.
    CHECK(!download_is_asking(LINK(1)));
    press(KEY_BACKSPACE); // the same as Escape where there is no text box
    settle();
    CHECK(typing && !book->title && search->count == 2);

    // Now it is there twice, and both only open it.
    int asked = counted(&web.asked);
    for (int i = 1; i <= 2; i++) {
        for (int k = 0; k < i; k++)
            press(KEY_DOWN);
        settle();
        press(KEY_ENTER);
        settle();
        CHECK(book->title && strcmp(book->title, "New Adventure") == 0);
        press(KEY_BACK);
        settle();
    }
    CHECK(counted(&web.asked) == asked);

    // Whoever goes on typing is not taken elsewhere.
    for (int i = 0; i < 3; i++)
        press(KEY_DOWN);
    draw();
    press(KEY_ENTER); // "Volumes"
    draw();
    type("many");
    WAIT_FOR(exists(books, "Volumes"))
    WAIT_FOR(library_find("Volumes"))
    settle();
    CHECK(typing && !book->title);

    // More results come when the end is near, without what is there already, and before the
    // covers that nobody has begun to load.
    WAIT_FOR(search->state == SEARCH_DONE)
    WEB(web.covers = 0);
    CHECK(search->count == 20 && search->more);
    for (int i = 0; i < 22; i++) {
        press(KEY_DOWN);
        draw();
    }
    WEB(web.covers = 1);
    WAIT_FOR(search->count == 25)
    WEB(web.covers = -1);
    CHECK(!search->more);
    settle();
    for (int i = 0; i < 25; i++) {
        char title[20];
        snprintf(title, sizeof title, "Many %d", i);
        CHECK(strcmp(search->results[i].about.title, title) == 0);
    }

    // Typing on while the site is busy: only the last words count.
    WEB(web.busy = 1);
    app_event(&(Event){.type = EVENT_KEY, .key = KEY_A, .control = true});
    type("nothing at all");
    int searches = counted(&web.searches);
    for (int i = 0; i < 30; i++)
        draw();
    CHECK(search->state == SEARCH_RUNNING && search->count == 25); // still there
    app_event(&(Event){.type = EVENT_KEY, .key = KEY_A, .control = true});
    type("new adv");
    WAIT_FOR(search->state == SEARCH_DONE)
    CHECK(search->count == 2 && counted(&web.searches) <= searches + 2);
    app_event(&(Event){.type = EVENT_KEY, .key = KEY_A, .control = true});
    type("nothing at all");
    WAIT_FOR(search->state == SEARCH_DONE && search->count == 0)

    // While the site is down it says so, and Enter tries again.
    WEB(web.closed = true);
    type("x");
    WAIT_FOR(search->state == SEARCH_FAILED)
    CHECK(strstr(search->error, "is down") && error_is_temporary(search->error));
    settle();
    WEB(web.closed = false);
    press(KEY_ENTER);
    WAIT_FOR(search->state == SEARCH_DONE)
    app_event(&(Event){.type = EVENT_KEY, .key = KEY_BACKSPACE, .control = true});
    for (int i = 0; i < 30; i++)
        press(KEY_BACKSPACE);
    settle();
    CHECK(search->state == SEARCH_NONE);

    // Pasted words are looked for, a pasted link is added.
    paste("new adv\n");
    WAIT_FOR(search->state == SEARCH_DONE)
    CHECK(search->count == 2);
    paste(LINK(3));
    WAIT_FOR(book->title)
    settle();
    CHECK(strcmp(book->title, "_._.._bad_title") == 0);
    press(KEY_BACK);
    press(KEY_BACK);
    settle();
    CHECK(!typing);

    // A manga that is only on disk gets a source.
    app_show_manga("C cover");
    settle();
    CHECK(strcmp(book->title, "C cover") == 0 && book->stored.source_count == 0);
    int chapters = book->chapter_count;
    press(KEY_S);
    WAIT_FOR(search->state == SEARCH_DONE && counted(&web.searches) > searches)
    CHECK(typing && strcmp(book->title, "C cover") == 0);
    press(KEY_BACK); // not now
    settle();
    CHECK(!typing && strcmp(book->title, "C cover") == 0 && book->stored.source_count == 0);
    press(KEY_S);
    draw();
    type("new adv");
    WAIT_FOR(search->state == SEARCH_DONE && search->count == 2)
    settle();
    click_at(400, 250); // the first result only opens up
    settle();
    CHECK(typing && on_screen(0x7C9CFF) && !download_is_asking(LINK(1)));
    scroll(5000, false, false);
    settle();
    click_at(820, 90); // nothing but the search box is there
    settle();
    CHECK(typing);
    scroll(-5000, false, false);
    settle();
    click_at(820, 200); // its button
    WAIT_FOR(!typing)
    WAIT_FOR(book->stored.source_count == 1)
    settle();
    CHECK(strcmp(book->title, "C cover") == 0 && book->chapter_count >= chapters);
    CHECK(strcmp(book->stored.sources[0].url, LINK(1)) == 0);
    press(KEY_BACK);
    settle();
    CHECK(!book->title && !typing);
}

// Starts and ends in the library.
static void test_downloads(const char *books)
{
    const int x = WIDTH / 2, y = HEIGHT / 2;
    Book *book = book_update();
    char folder[200];
    snprintf(folder, sizeof folder, "%s/New Adventure", books);

    // Things that are not links to a manga.
    static const char *const wrong[] = {"", "hello", "https://mangadex.org/", "file:///etc/passwd",
        "https://evil.example/title/" UUID(1), "https://mangadex.org/title/not-an-id",
        "https://mangadex.org/title/" UUID(1) "../x", "https://mangadex.org/chapter/" UUID(1)};
    for (size_t i = 0; i < sizeof wrong / sizeof *wrong; i++) {
        paste(wrong[i]);
        settle();
        CHECK(!book->title);
    }
    CHECK(counted(&web.asked) == 0);

    // The site is down, and then does not know it.
    WEB(web.down = true);
    paste(LINK(1));
    WAIT_FOR(counted(&web.asked) == 4) // then it gives up
    settle();
    CHECK(!book->title && !exists(books, "New Adventure"));
    WEB(web.down = false);
    int asked = counted(&web.asked);
    paste(LINK(9));
    WAIT_FOR(counted(&web.asked) > asked)
    settle();
    CHECK(!book->title);

    // Now it works, after the site has asked for patience. There is space around it.
    WEB(web.busy = 2);
    paste("  https://www.mangadex.org/title/" UUID(1) "/new-adventure?tab=chapters\r\n");
    WAIT_FOR(book->title)
    settle();
    CHECK(strcmp(book->title, "New Adventure") == 0 && exists(folder, "cover.bmp"));
    CHECK(library_find("New Adventure") && library_find("New Adventure")->chapters == 0);
    CHECK(book->stored.tag_count == 2 && book->stored.source_count == 1);
    static const char *const titles[] = {"Chapter 1: One", "Chapter 2", "Chapter 2.5",
                                         "Chapter 10a: Odd"};
    CHECK(book->chapter_count == 4);
    for (int i = 0; i < 4; i++)
        CHECK(strcmp(book->chapters[i].title, titles[i]) == 0 && !book->chapters[i].path);
    CHECK(strcmp(book->chapters[0].offer->team, "One & Two") == 0);
    CHECK(book->stored.language_count == 2 &&
          strcmp(book->stored.languages[1].code, "es-419") == 0);

    // One chapter, with its key. A second time changes nothing.
    press(KEY_HOME);
    press(KEY_D);
    press(KEY_D);
    CHECK(book->reading == -1);
    // Nor does it when all is done, but the screen does not know yet.
    for (int tries = 0; !exists(folder, "Chapter 1/003.bmp"); tries++) {
        CHECK(tries < 20000);
        pass_time(16000000);
        SLEEP_MS(1);
    }
    SLEEP_MS(50);
    press(KEY_D);
    WAIT_FOR(book->chapters[0].path)
    CHECK(download_info("New Adventure", "Chapter 1").state == DOWNLOAD_NONE);
    settle();
    CHECK(book->chapters[0].pages == 3 && counted(&web.pages) == 3);
    CHECK(exists(folder, "Chapter 1/001.bmp") && exists(folder, "Chapter 1/003.bmp"));
    CHECK(strcmp(site_of(&book->chapters[0]), "MangaDex") == 0);
    WAIT_FOR(counted(&web.reports) == 3)
    press(KEY_ENTER);
    press(KEY_HOME);
    settle();
    CHECK(book->reading == 0 && color_at(x, y, RED));

    // The next one arrives while this one is being read.
    CHECK(download_chapter("New Adventure", "Chapter 2", "MangaDex",
                           book->chapters[1].offer->url, book->chapters[1].offer->id));
    WAIT_FOR(book->chapters[1].path)
    press(KEY_END);
    settle();
    CHECK(color_at(x, y, BLUE));
    press(KEY_RIGHT);
    settle();
    CHECK(book->reading == 1 && color_at(x, y, RED));
    press(KEY_BACK);
    settle();

    // A page is missing: what is there stays, and the next attempt only gets the rest.
    WEB(web.broken_page = 1);
    press(KEY_HOME);
    press(KEY_DOWN);
    press(KEY_DOWN);
    press(KEY_D);
    WAIT_FOR(download_info("New Adventure", "Chapter 2.5").state == DOWNLOAD_FAILED)
    settle();
    CHECK(!book->chapters[2].path && !exists(folder, "Chapter 2.5"));
    WEB(web.broken_page = -1; web.pages = 0);
    press(KEY_D);
    WAIT_FOR(book->chapters[2].path)
    CHECK(counted(&web.pages) == 1 && exists(folder, "Chapter 2.5/002.bmp"));
    CHECK(book->chapters[2].pages == 3);

    // Stopping, in the middle of loading and before it.
    WEB(web.slow = true);
    press(KEY_DOWN);
    press(KEY_D);
    WAIT_FOR(download_info("New Adventure", "Chapter 10a_ Odd").total == 3)
    CHECK(download_busy("New Adventure"));
    download_cancel("New Adventure", NULL);
    CHECK(!download_busy("New Adventure"));
    WEB(web.slow = false);
    press(KEY_D);
    download_cancel("New Adventure", NULL);
    store_remove_download("New Adventure", NULL); // the screen does both
    settle();
    CHECK(!book->chapters[3].path);

    // After a while the site has more. What is on disk stays.
    WEB(web.more = true);
    press(KEY_F5);
    WAIT_FOR(book->chapter_count == 5)
    settle();
    CHECK(strcmp(book->chapters[3].title, "Chapter 6: New") == 0);
    CHECK(book->chapters[0].path && book->chapters[2].path && !book->chapters[3].path);
    CHECK(strcmp(site_of(&book->chapters[2]), "MangaDex") == 0);

    // Another source for the open manga, by way of the menu.
    int before = pastes;
    pick(KEY_S, KEY_DOWN, 2);
    CHECK(pastes == before + 1);
    paste(LINK(4));
    WAIT_FOR(book->stored.source_count == 2)
    settle();
    CHECK(strcmp(book->title, "New Adventure") == 0 && !exists(books, "Shingeki no Kyojin"));
    press(KEY_BACK);
    settle();

    // Volumes that all start with chapter 1.
    paste(LINK(2));
    WAIT_FOR(book->title)
    settle();
    CHECK(strcmp(book->title, "Volumes") == 0 && book->chapter_count == 3);
    CHECK(strcmp(book->chapters[1].title, "Vol. 1 Chapter 2") == 0);
    CHECK(strcmp(book->chapters[2].title, "Vol. 2 Chapter 1: Again") == 0);
    CHECK(book->stored.languages[0].chapters == 3);
    // All of it, with the button.
    click_at(660, 228); // below the line with its other title
    WAIT_FOR(book->chapters[0].path && book->chapters[1].path && book->chapters[2].path)
    CHECK(exists(books, "Volumes/Vol. 2 Chapter 1/003.bmp"));
    press(KEY_F5); // finds the folders again by their names
    settle();
    CHECK(book->chapter_count == 3 && strcmp(book->chapters[2].name, "Vol. 2 Chapter 1") == 0 &&
          book->chapters[2].offer_count == 1);
    press(KEY_BACK);
    settle();
    CHECK(library_find("Volumes")->chapters == 3);

    // One more arrives just after its folder has been read.
    library_reload("Volumes");
    draw();
    SLEEP_MS(50);
    fs_make_dirs(inside(books, "Volumes/Late"));
    library_reload("Volumes");
    settle();
    CHECK(library_find("Volumes")->chapters == 4);

    // A title cannot lead out of the library.
    paste(LINK(3));
    WAIT_FOR(book->title)
    settle();
    CHECK(strcmp(book->title, "_._.._bad_title") == 0 && exists(books, book->title));
    press(KEY_BACK);
    settle();
    WEB(web.more = false);
}

static void open_first(void)
{
    settle();
    press(KEY_HOME);
    settle();
    click_at(100, recent_update(library_update(), WIDTH) ? 400 : 200);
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
    CHECK(!book->chapters[2].progress.read);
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
    CHECK(!book->chapters[2].progress.read);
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
    app_event(&(Event){.type = EVENT_CLICK, .x = 400, .y = FIRST_ROW});
    settle();
    CHECK(book->reading == -1);

    // Clicking the first chapter opens it.
    click_at(400, FIRST_ROW);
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
    point_at(x, y);
    for (int i = 0; i < 5; i++)
        scroll(-120, false, true);
    settle();
    CHECK(color_at(50, y, GREEN));
    pass_time(1000000000);
    app_event(&(Event){.type = EVENT_CLICK, .x = x, .y = y});
    point_at(10, 10);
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
    point_at(40, 20);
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
    settings_set((Settings){.no_updates = true});
    while (book->title) {
        press(KEY_BACK);
        settle();
    }
    press(KEY_F5);
    settle();
}

// Downloads that were not over when the program ended.
static void test_remembering(const char *books)
{
    static const char manga[] = "New Adventure", odd[] = "Chapter 10a_ Odd";
    Book *book = book_update();
    char folder[200], other[200];
    snprintf(folder, sizeof folder, "%s/New Adventure", books);
    snprintf(other, sizeof other, "%s/../away", books);
    CHECK(ask("SELECT count(*) FROM download") == 0); // all of those before are over
    CHECK(ask("PRAGMA user_version") == 10);
    char *full = fs_absolute(books);
    CHECK(full && exists(full, "New Adventure/cover.bmp")); // also in what is a full path
    free(full);

    app_show_manga(manga);
    settle();
    CHECK(book->chapter_count == 5 && !book->chapters[3].path && !book->chapters[4].path);
    WEB(web.slow = true);
    press(KEY_HOME);
    press(KEY_END);
    press(KEY_D); // 10a
    press(KEY_UP);
    press(KEY_D); // 6
    WAIT_FOR(download_info(manga, odd).total == 3)
    app_stop();
    CHECK(ask("SELECT count(*) FROM download") == 2);

    // It goes on without being asked, in the same order, and nothing else was forgotten.
    app_start(books);
    WAIT_FOR(download_info(manga, odd).total == 3)
    CHECK(download_info(manga, "Chapter 6").state != DOWNLOAD_NONE && !book->title);
    app_show_manga(manga);
    settle();
    WEB(web.slow = false);
    WAIT_FOR(book->chapters[3].path && book->chapters[4].path)
    CHECK(exists(folder, "Chapter 10a_ Odd/003.bmp") && exists(folder, "Chapter 6/003.bmp"));
    press(KEY_BACK);
    settle();
    app_stop();
    CHECK(ask("SELECT count(*) FROM download") == 0);
    CHECK(ask("SELECT count(*) FROM chapter WHERE name LIKE 'Chapter 10a%' AND origin") == 1);

    // Once more, but the site is down. That is worth another attempt the next time.
    CHECK(fs_rename(inside(books, "New Adventure/Chapter 10a_ Odd"), other));
    app_start(books);
    app_show_manga(manga);
    settle();
    CHECK(!book->chapters[4].path);
    WEB(web.down = true);
    press(KEY_END);
    press(KEY_D);
    WAIT_FOR(download_info(manga, odd).state == DOWNLOAD_FAILED)
    settle();
    app_stop();
    CHECK(ask("SELECT count(*) FROM download") == 1);
    // Other failures would only happen again.
    WEB(web.down = false; web.broken_page = 1);
    app_start(books);
    WAIT_FOR(download_info(manga, odd).state == DOWNLOAD_FAILED)
    settle();
    CHECK(download_info(manga, odd).state == DOWNLOAD_FAILED); // still shown
    app_stop();
    CHECK(ask("SELECT count(*) FROM download") == 0);
    WEB(web.broken_page = -1);

    // What was stopped does not come back, be it one or all of them.
    app_start(books);
    app_show_manga(manga);
    settle();
    WEB(web.slow = true);
    press(KEY_END);
    for (int i = 0; i < 2; i++) {
        press(KEY_D);
        WAIT_FOR(download_info(manga, odd).total == 3)
        settle();
        if (i == 0)
            click_at(825, 513); // in the row
        else
            click_at(660, 228); // above the chapters
        settle();
        CHECK(!download_busy(manga));
    }
    // Nor does one that has failed; it can be taken off the list.
    WEB(web.slow = false; web.down = true);
    press(KEY_D);
    WAIT_FOR(download_info(manga, odd).state == DOWNLOAD_FAILED)
    settle();
    click_at(825, 513);
    settle();
    CHECK(download_info(manga, odd).state == DOWNLOAD_NONE);
    WEB(web.down = false);
    app_stop();
    CHECK(ask("SELECT count(*) FROM download") == 0);

    // The program was killed right after a chapter was complete.
    static const char left[] = "INSERT INTO download(manga, chapter, offer) SELECT source.manga,"
                               " 'Chapter 10a_ Odd', offer.id FROM offer JOIN source"
                               " ON source.id = offer.source WHERE offer.url LIKE '%/00000014-%'"
                               " AND source.url LIKE '%/00000001-%'";
    ask("UPDATE chapter SET origin = NULL WHERE name LIKE 'Chapter 10a%'");
    ask(left);
    CHECK(fs_rename(other, inside(books, "New Adventure/Chapter 10a_ Odd")));
    int asked = counted(&web.asked);
    app_start(books);
    WAIT_FOR(ask("SELECT count(*) FROM download") == 0)
    settle();
    app_stop();
    CHECK(counted(&web.asked) == asked);
    CHECK(ask("SELECT count(*) FROM chapter WHERE name LIKE 'Chapter 10a%' AND origin") == 1);

    // A manga that is gone does not come back, but it may just be on another disk.
    CHECK(fs_rename(folder, other));
    ask(left);
    app_start(books);
    for (int i = 0; i < 100; i++) {
        settle();
        SLEEP_MS(1);
    }
    CHECK(!download_busy(manga) && !exists(books, manga));
    app_stop();
    CHECK(ask("SELECT count(*) FROM download") == 1 && counted(&web.asked) == asked);
    CHECK(fs_rename(other, folder));
    ask("DELETE FROM download");
    app_start(books);
    settle();
}

// Takes away what the tests have added to the library.
static void check_typed(const char *typed, const char *expected)
{
    char *path = fs_typed_folder(typed);
    CHECK(expected ? path && strcmp(path, expected) == 0 : !path);
    free(path);
}

static void test_typed_folders(void)
{
    check_typed("", NULL);
    check_typed("Manga", NULL);
    check_typed("./Manga", NULL);
    check_typed("\"\"", NULL);
#ifdef _WIN32
    check_typed("C:\\My manga\\", "C:/My manga");
    check_typed("\"D:\\a\\b\"", "D:/a/b");
    check_typed("d:/", "d:/");
    check_typed("d:", NULL);
    check_typed("/a", NULL);
    check_typed("\\\\server\\share\\", "//server/share");
#else
    check_typed("/", "/");
    check_typed("  /a/My manga// ", "/a/My manga");
    check_typed("'/a/b'", "/a/b");
    check_typed("/a/~", "/a/~");
    char *old = fs_join(getenv("HOME"), ""); // which is not a whole path in this test
    SET_ENV("HOME", "/home/me");
    check_typed("~", "/home/me");
    check_typed("~/My manga/", "/home/me/My manga");
    check_typed("~you/a", NULL);
    old[strlen(old) - 1] = 0;
    SET_ENV("HOME", old);
    free(old);
#endif
}

// Replaces what is in the box of the settings.
static void choose_folder(const char *path)
{
    press(KEY_S);
    settle();
    CHECK(typing);
    paste(path);
    press(KEY_ENTER);
    settle();
}

// Whole, as somebody would type it.
static char *whole(const char *folder)
{
    char *path = fs_absolute(folder);
    CHECK(path);
#ifdef _WIN32
    if (strncmp(path, "\\\\?\\", 4) == 0)
        memmove(path, path + 4, strlen(path + 4) + 1);
#endif
    return path;
}

// The library in another folder, with a database of its own to begin with.
static void test_library_folder(const char *root)
{
    char *data = fs_data_dir(), *database = fs_join(data, "library.db");
    CHECK(fs_rename(database, inside(root, "junk.db")));
    free(database);
    free(data);

    char first[100], *top = whole(root);
    snprintf(first, sizeof first, "%s/first", root);
    write_picture(inside(first, "One/Chapter 1"), "1.bmp", 0xC00000);
    write_picture(inside(first, "One/Chapter 1"), "2.bmp", 0x00C000);
    write_picture(inside(first, "Two/Chapter 1"), "1.bmp", 0x0000C0);
    app_start(first);
    Library *library = settle();
    CHECK(library->count == 2);
    open_first();
    CHECK(strcmp(book_update()->title, "One") == 0);
    book_mark(0, true);
    press(KEY_BACK);

    // Nothing changes if it cannot be used.
    char *file = fs_join(top, "file");
    CHECK(fs_write(inside(root, "file"), "x", 1));
    choose_folder("somewhere/else");
    CHECK(typing && strcmp(library_path(), first) == 0 && library->count == 2);
    press(KEY_BACK);
    choose_folder(file);
    CHECK(typing && strcmp(library_path(), first) == 0 && !settings_get()->library[0]);
    char large[400];
    memset(large, 'a', sizeof large);
    large[0] = '/';
    large[sizeof large - 1] = 0;
    paste(large); // must not end up as the first part of it
    press(KEY_BACK);
    settle();
    CHECK(!typing && library->count == 2);
    free(file);

    // A new folder gets made. Downloads that were not finished stay with the old one.
    WEB(web.slow = true);
    paste(LINK(1));
    WAIT_FOR(book_update()->title && book_update()->listed && book_update()->chapter_count > 1)
    settle();
    press(KEY_HOME);
    press(KEY_D);
    WAIT_FOR(download_busy("New Adventure"))
    press(KEY_BACK);
    settle();
    char *second = fs_join(top, "a new/second one");
    choose_folder(second);
    WEB(web.slow = false);
    CHECK(!typing && library->state == LIBRARY_READY && library->count == 0);
    CHECK(exists(root, "a new/second one") && !download_busy("New Adventure"));
    CHECK(settings_get()->library[0] && strcmp(library_path(), settings_get()->library) == 0);
    char *config = fs_config_dir(), *path = fs_join(config, "settings.txt");
    size_t size = 0;
    char *text = (char *)fs_read(path, 1000, &size);
    CHECK(text && size > 11 && text[size - 1] == '\n');
    CHECK(memcmp(text + size - 12, "/second one\n", 12) == 0);
    free(text);
    free(path);
    free(config);

    // What is added goes there.
    paste(LINK(2));
    WAIT_FOR(exists(second, "Volumes") && book_update()->title)
    settle();
    CHECK(!exists(first, "Volumes"));
    press(KEY_BACK);

    // Back again, and the download goes on.
    char *old = whole(first);
    choose_folder(old);
    WAIT_FOR(exists(first, "New Adventure/Chapter 1"))
    WAIT_FOR(!download_busy("New Adventure"))
    library = settle();
    CHECK(library->count == 3);

    // Moving the folder keeps what is known. A folder that has something else does not get it.
    char *moved = fs_join(top, "moved");
    choose_folder(second);
    CHECK(fs_rename(first, inside(root, "moved")));
    write_picture(inside(root, "other/Three"), "1.bmp", 0xC00000);
    char *other = fs_join(top, "other");
    choose_folder(other);
    CHECK(library->count == 1);
    choose_folder(moved);
    CHECK(library->count == 3);
    press(KEY_HOME);
    press(KEY_RIGHT);
    press(KEY_RIGHT);
    press(KEY_ENTER);
    settle();
    CHECK(strcmp(book_update()->title, "One") == 0);
    CHECK(book_update()->chapters[0].progress.read);
    press(KEY_BACK);

    // Nothing in the box: the usual one.
    press(KEY_S);
    press(KEY_BACKSPACE);
    press(KEY_ENTER);
    settle();
    char *usual = fs_default_library();
    CHECK(strcmp(library_path(), usual) == 0 && !settings_get()->library[0]);
    CHECK(library->count == 0);
    free(usual);
    app_stop();
    free(old);
    free(other);
    free(moved);
    free(second);
    free(top);
}

// Presses Delete and answers the question.
static void delete_selected(bool yes)
{
    press(KEY_DELETE);
    settle();
    CHECK(ui_menu_is_open());
    if (!yes)
        press(KEY_DOWN);
    press(KEY_ENTER);
    draw();
    CHECK(!ui_menu_is_open());
}

// Whether the trash has this file, and if so, whether the text is in it.
static bool in_trash(const char *name, const char *text)
{
#if defined(_WIN32) || defined(__APPLE__)
    (void)name, (void)text; // out of reach
    return true;
#else
    char *folder = fs_join(getenv("XDG_DATA_HOME"), "Trash"), *path = fs_join(folder, name);
    uint64_t length, modified;
    bool found = fs_stat(path, &length, &modified);
    size_t size = 0;
    char *file = found && text ? (char *)fs_read(path, 5000, &size) : NULL;
    if (text) {
        char copy[5001] = "";
        memcpy(copy, file ? file : "", size);
        found = strstr(copy, text) != NULL;
    }
    free(file);
    free(path);
    free(folder);
    return found;
#endif
}

static void open_manga(const char *title)
{
    app_show_manga(title);
    settle();
    CHECK(strcmp(book_update()->title, title) == 0);
}

// In a library of its own.
static void test_deleting(const char *root)
{
    char books[100];
    snprintf(books, sizeof books, "%s/deleting", root);
    write_picture(inside(books, "Own 100%/Chapter 1"), "1.bmp", RED);
    write_picture(inside(books, "Own 100%/Chapter 2"), "1.bmp", GREEN);
    write_picture(inside(books, "Own 100%/Chapter 3"), "1.bmp", BLUE);
    write_picture(inside(books, "Loose"), "1.bmp", RED);
    write_picture(inside(books, "Keep/Chapter 1"), "1.bmp", RED);
    write_picture(inside(books, "Gone/Chapter 1"), "1.bmp", RED);
    app_start(books);
    Library *library = settle();
    Book *book = book_update();
    CHECK(library->count == 4);

    // A chapter that is nowhere else goes from the list. Not if the user thinks better of it.
    open_manga("Own 100%");
    press(KEY_HOME);
    press(KEY_DOWN);
    delete_selected(false);
    settle();
    CHECK(exists(books, "Own 100%/Chapter 2") && book->chapter_count == 3);
    delete_selected(true);
    WAIT_FOR(!exists(books, "Own 100%/Chapter 2") && book->chapter_count == 2)
    settle();
    CHECK(strcmp(book->chapters[1].name, "Chapter 3") == 0);
    CHECK(in_trash("files/Chapter 2/1.bmp", NULL));
    CHECK(in_trash("info/Chapter 2.trashinfo", "/deleting/Own%20100%25/Chapter%202\n"));
    CHECK(in_trash("info/Chapter 2.trashinfo", "\nDeletionDate=20"));
    CHECK(library_find("Own 100%")->chapters == 2);

    // With the mouse: the button in the row of the first chapter.
    point_at(700, FIRST_ROW + 20);
    settle();
    click_at(868 + 12 - 15, FIRST_ROW + 20);
    draw();
    CHECK(ui_menu_is_open() && book->reading < 0);
    press(KEY_BACK);
    settle();
    CHECK(book->chapter_count == 2);

    // It is being read when it goes.
    app_remove("Own 100%", "Chapter 1");
    app_show_chapter(0);
    WAIT_FOR(!exists(books, "Own 100%/Chapter 1") && book->chapter_count == 1)
    settle();
    CHECK(book->reading < 0 && strcmp(book->chapters[0].name, "Chapter 3") == 0);
    press(KEY_BACK);
    settle();

    // Pages without a folder of their own are all there is, so the manga goes.
    open_manga("Loose");
    press(KEY_HOME);
    delete_selected(true);
    WAIT_FOR(!library_find("Loose")) // on Windows the folder goes a moment earlier
    settle();
    CHECK(!exists(books, "Loose") && !book->title && library->count == 3);
    // Those behind it have moved up, with their covers.
    for (int i = 0; i < 3; i++)
        CHECK(library->manga[i].cover.width &&
              near_color(library->manga[i].cover.pixels[COVER_W * COVER_H / 2],
                         strcmp(library->manga[i].title, "Own 100%") == 0 ? BLUE : RED));
    CHECK(in_trash("files/Loose/1.bmp", NULL));
    CHECK(ask("SELECT count(*) FROM manga WHERE deleted AND name = 'Loose'") == 1);

    // Somebody else was faster.
    char away[100];
    snprintf(away, sizeof away, "%s/away", root);
    CHECK(fs_rename(inside(books, "Gone"), away));
    app_remove("Gone", NULL);
    WAIT_FOR(!library_find("Gone"))
    settle();
    CHECK(library->count == 2 && !remove_is_going("Gone", NULL));

    // From a website: a chapter stays in the list, and can be downloaded again.
    WEB(web.slow = false);
    paste(LINK(1));
    WAIT_FOR(book->title && book->listed && book->chapter_count == 4)
    settle();
    press(KEY_HOME);
    press(KEY_D);
    WAIT_FOR(book->chapters[0].path)
    settle();
    book_mark(0, true);
    delete_selected(true);
    WAIT_FOR(!book->chapters[0].path)
    settle();
    CHECK(!exists(books, "New Adventure/Chapter 1") && book->chapter_count == 4);
    CHECK(book->chapters[0].progress.read && book->chapters[0].offer);
    CHECK(in_trash("files/Chapter 1/1.bmp", NULL) && in_trash("files/Chapter 1.2/001.bmp", NULL));
    press(KEY_DELETE); // there is nothing to delete
    settle();
    CHECK(!ui_menu_is_open());
    press(KEY_D);
    WAIT_FOR(book->chapters[0].path)

    // All of it, while the rest is on its way. Nothing may bring it back.
    WEB(web.slow = true);
    for (int i = 1; i < 4; i++) {
        press(KEY_DOWN);
        press(KEY_D);
    }
    WAIT_FOR(download_info("New Adventure", "Chapter 2").total == 3)
    press(KEY_F5);
    settle();
    app_remove("New Adventure", NULL);
    CHECK(!book->title);
    app_show_manga("New Adventure"); // too late
    CHECK(!book->title);
    WAIT_FOR(!library_find("New Adventure"))
    WEB(web.slow = false);
    settle();
    SLEEP_MS(100);
    settle();
    CHECK(!exists(books, "New Adventure") && !download_busy("New Adventure"));
    CHECK(in_trash("files/New Adventure/Chapter 1/001.bmp", NULL));
    CHECK(library->count == 2);
    press(KEY_F5);
    settle();
    CHECK(library->count == 2);
    for (int i = 0; ask("SELECT count(*) FROM download") > 0; i++) {
        CHECK(i < 1000);
        SLEEP_MS(1);
    }

    // Added once more, it knows what was read.
    paste(LINK(1));
    WAIT_FOR(book->title && book->listed && book->chapter_count == 4)
    settle();
    CHECK(book->chapters[0].progress.read && !book->chapters[0].path);
    CHECK(ask("SELECT deleted FROM manga WHERE name = 'New Adventure'"
              " ORDER BY id DESC") == 0);

    // The program ends right after the question was answered. In the library this time.
    press(KEY_BACK);
    settle();
    open_manga("Keep");
    book_mark(0, true);
    press(KEY_BACK);
    press(KEY_HOME);
    settle();
    press(KEY_BACK);
    press(KEY_RIGHT);
    press(KEY_RIGHT);
    delete_selected(true); // Keep, New Adventure, Own 100%
    app_stop();
    CHECK(!exists(books, "New Adventure") && exists(books, "Keep") && exists(books, "Own 100%"));

    // What was deleted does not count when the library moves.
    char moved[100];
    snprintf(moved, sizeof moved, "%s/moved again", root);
    CHECK(fs_rename(books, moved));
    app_start(moved);
    settle();
    open_manga("Keep");
    CHECK(book->chapters[0].progress.read);
    app_stop();
}

// A page of one color that takes little space on disk, however large it is: a lossless
// WebP picture in which every pixel is the only one there is, so that none takes any bits.
static void write_plain_page(const char *folder, const char *name, int w, int h, uint32_t color)
{
    unsigned char file[48] = "RIFF\x28\0\0\0WEBPVP8L\x1C\0\0\0\x2F";
    const struct {
        uint32_t value;
        int bits;
    } fields[] = {
        {(uint32_t)w - 1, 14}, {(uint32_t)h - 1, 14}, {0, 1}, {0, 3}, // no opacity, version
        {0, 3}, // nothing special
        // Five codes with one symbol of 8 bits: green, red, blue, opacity, distance.
        {5, 3}, {color >> 8 & 255, 8}, {5, 3}, {color >> 16 & 255, 8}, {5, 3}, {color & 255, 8},
        {5, 3}, {255, 8}, {5, 3}, {0, 8}};
    int at = 21 * 8;
    for (size_t i = 0; i < sizeof fields / sizeof *fields; i++)
        for (int bit = 0; bit < fields[i].bits; bit++, at++)
            file[at / 8] |= (unsigned char)((fields[i].value >> bit & 1) << at % 8);
    fs_make_dirs(folder);
    char *path = fs_join(folder, name);
    CHECK(fs_write(path, file, sizeof file));
    free(path);
}

// Which pages are in memory, such as "-##---".
static const char *pages_loaded(void)
{
    static char text[16];
    const Book *book = book_update();
    CHECK(book->page_count < (int)sizeof text);
    for (int i = 0; i < book->page_count; i++) {
        text[i] = book->pages[i].state == PAGE_LOADED ? '#' : '-';
        CHECK((text[i] == '#') == (book->pages[i].part_count > 0));
    }
    text[book->page_count] = 0;
    return text;
}

// Pages take only so much memory.
static void test_memory(const char *root)
{
    char books[100];
    snprintf(books, sizeof books, "%s/memory", root);
    const int x = WIDTH / 2, y = HEIGHT / 2;
    static const uint32_t colors[] = {RED, GREEN, BLUE, YELLOW, PINK, RED, GREEN, BLUE};
    char path[200], name[16];
    for (int i = 0; i < 8; i++) {
        snprintf(name, sizeof name, "%d.webp", i + 1);
        snprintf(path, sizeof path, "%s/Long/Chapter 1", books); // 73 MB each, so 3 fit
        write_plain_page(path, name, 1600, 12000, colors[i]);
        snprintf(path, sizeof path, "%s/Long/Chapter 2", books); // 98 MB each, so 2 fit
        write_plain_page(path, name, 1600, 16000, colors[i]);
        snprintf(path, sizeof path, "%s/Long/Chapter 3", books);
        write_plain_page(path, name, 400, 600, colors[i]);
    }
    for (int i = 0; i < 104; i++) {
        bool large = i < 4;
        snprintf(name, sizeof name, "%d.webp", i + 1);
        snprintf(path, sizeof path, "%s/Many/Chapter %d", books, large ? 1 : 2);
        write_plain_page(path, name, large ? 1600 : 40, large ? 12000 : 60, colors[i % 8]);
    }
    app_start(books);
    settle();
    open_manga("Long");
    Book *book = book_update();
    CHECK(book->chapter_count == 3 && book->stored.chapter_count == 0); // none was opened
    press(KEY_HOME);
    press(KEY_ENTER);
    // The next page does not wait for the first, but the others do: they may be too large.
    WAIT_FOR(book->pages_listed)
    CHECK(book->pages[1].state != PAGE_UNLOADED && book->pages[2].state == PAGE_UNLOADED);
    press(KEY_1);
    press(KEY_HOME);
    settle();
    CHECK(book->reading == 0 && color_at(x, y, RED));
    CHECK(strcmp(pages_loaded(), "###-----") == 0);
    for (int i = 1; i < 4; i++) {
        press(KEY_RIGHT);
        settle();
        CHECK(color_at(x, y, colors[i]));
    }
    CHECK(strcmp(pages_loaded(), "--###---") == 0);
    CHECK(book->pages[0].height == 12000); // still known
    // Standing still, nothing is loaded only to be dropped again.
    for (int i = 0; i < 20; i++) {
        draw();
        for (int k = 0; k < book->page_count; k++)
            CHECK(book->pages[k].state != PAGE_LOADING);
    }

    // The closest pages are there even if that is too much.
    for (int i = 0; i < 5; i++) {
        press(KEY_RIGHT);
        settle();
    }
    // That was the last page and the next chapter.
    CHECK(book->reading == 1 && color_at(x, y, RED) && strcmp(pages_loaded(), "##------") == 0);
    press(KEY_RIGHT);
    settle();
    CHECK(color_at(x, y, GREEN) && strcmp(pages_loaded(), "###-----") == 0);
    // A strip knows how far away they are, but only once the first is there. Until then the
    // next one loads too, and it stays because there is room. Here, a page is 8000 high.
    press(KEY_BACK);
    settle();
    press(KEY_ENTER);
    press(KEY_3);
    press(KEY_HOME);
    settle();
    CHECK(book->reading == 1 && color_at(x, y, RED) && strcmp(pages_loaded(), "##------") == 0);
    scroll(3000, false, false);
    settle();
    CHECK(color_at(x, y, RED) && strcmp(pages_loaded(), "##------") == 0);
    scroll(5500, false, false); // over the edge and back
    settle();
    CHECK(color_at(x, y, GREEN) && strcmp(pages_loaded(), "##------") == 0);
    scroll(-1000, false, false);
    settle();
    CHECK(color_at(x, y, RED));
    scroll(5000, false, false); // too far from the first page now
    settle();
    CHECK(color_at(x, y, GREEN) && strcmp(pages_loaded(), "-##-----") == 0);
    // Back up again, to pages that were dropped: they still have the same height.
    scroll(16000, false, false); // the target moves at once, and the pages on the way load
    settle();
    CHECK(color_at(x, y, YELLOW) && pages_loaded()[0] == '-');
    scroll(-28500, false, false);
    settle();
    CHECK(color_at(x, y, RED) && pages_loaded()[0] == '#');
    press(KEY_BACK);
    settle();

    // Usual pages are not affected.
    press(KEY_END);
    press(KEY_ENTER);
    press(KEY_1);
    press(KEY_HOME);
    settle();
    CHECK(book->reading == 2 && strcmp(pages_loaded(), "###-----") == 0);
    for (int i = 0; i < 3; i++) {
        press(KEY_RIGHT);
        settle();
    }
    CHECK(color_at(x, y, YELLOW) && strcmp(pages_loaded(), "-#####--") == 0);

    // Without the limit it is the whole chapter, also if that is more than can wait to
    // be loaded at once.
    Settings settings = *settings_get();
    settings.whole_chapter = true;
    settings_set(settings);
    settle();
    CHECK(color_at(x, y, YELLOW) && strcmp(pages_loaded(), "########") == 0);
    press(KEY_BACK);
    press(KEY_BACK);
    settle();
    open_manga("Many");
    press(KEY_HOME);
    press(KEY_ENTER);
    settle();
    CHECK(book->page_count == 4 && strcmp(pages_loaded(), "####") == 0); // 293 MB
    press(KEY_END);
    settle();
    CHECK(color_at(x, y, YELLOW) && strcmp(pages_loaded(), "####") == 0);
    press(KEY_RIGHT);
    settle();
    CHECK(book->reading == 1 && book->page_count == 100);
    for (int i = 0; i < 100; i++)
        CHECK(book->pages[i].state == PAGE_LOADED);
    settings.whole_chapter = false;
    settings_set(settings);
    settle();
    for (int i = 0; i < 100; i++)
        CHECK((book->pages[i].state == PAGE_LOADED) == (i < 4));
    app_stop();
}

// How many frames it takes until nothing changes any more.
static int frames_needed(void)
{
    int before = drawn;
    settle();
    return drawn - before - 3; // see settle
}

static void click_sidebar(int item)
{
    pass_time(1000000000);
    app_event(&(Event){.type = EVENT_CLICK, .x = 30, .y = 18 + 62 * (float)item + 30});
    app_event(&(Event){.type = EVENT_RELEASE, .x = 30, .y = 18 + 62 * (float)item + 30});
    settle();
}

// Which item of the sidebar is marked as the current one.
static int sidebar_item(void)
{
    int found = -1;
    for (int i = 0; i < SIDE_COUNT; i++)
        if (near_color(window[(18 + 62 * i + 5) * list.width + 12], 0x222228)) {
            CHECK(found < 0);
            found = i;
        }
    return found;
}

// How many chapters the row in the library has, which is asked for again.
static int recent_count(void)
{
    app_show_library();
    settle();
    return recent_update(library_update(), WIDTH);
}

// Opens a chapter where it was left, and turns to the last of so many pages from there.
static void read_pages(const char *manga, int chapter, int pages)
{
    open_manga(manga);
    app_show_chapter(chapter);
    settle();
    for (int i = 1; i < pages; i++) {
        press(KEY_RIGHT);
        settle();
    }
    press(KEY_BACK);
    settle();
    pass_time(5000000);
    SLEEP_MS(2); // the next one is read later than this
}

// Going on from the library with what was read last.
static void test_recent(const char *root)
{
    const float card_x = 200, card_y = 180;
    char books[100];
    snprintf(books, sizeof books, "%s/recent", root);
    for (int i = 1; i <= 3; i++) {
        char page[10];
        snprintf(page, sizeof page, "%d.bmp", i);
        write_picture(inside(books, "One/Chapter 1"), page, i == 2 ? GREEN : RED);
        write_picture(inside(books, "Two/Chapter 1"), page, BLUE);
    }
    write_picture(inside(books, "Two/Chapter 2"), "1.bmp", YELLOW);
    write_picture(inside(books, "Three/Chapter 1"), "1.bmp", PINK);
    app_start(books);
    settle();
    Book *book = book_update();
    CHECK(recent_count() == 0);

    // The last one comes first.
    read_pages("One", 0, 2);
    CHECK(recent_count() == 1 && strcmp(recent_manga(0), "One") == 0);
    read_pages("Two", 0, 2);
    CHECK(recent_count() == 2 && strcmp(recent_manga(0), "Two") == 0 &&
          strcmp(recent_manga(1), "One") == 0);
    CHECK(ask("SELECT pages FROM chapter JOIN manga ON manga.id = manga"
              " WHERE manga.name = 'Two' AND last_read") == 3);

    // A click leads right to the page, and from there the way back is the usual one.
    click_at(card_x, card_y);
    settle();
    CHECK(book->reading == 0 && strcmp(book->title, "Two") == 0 && book->page_count == 3);
    press(KEY_BACK);
    settle();
    CHECK(book->reading < 0 && strcmp(book->title, "Two") == 0);
    press(KEY_BACK);
    settle();
    CHECK(!book->title);

    // So do the keys: up from the covers, and along the row.
    press(KEY_RIGHT);
    press(KEY_UP);
    press(KEY_RIGHT);
    press(KEY_RIGHT); // there is no third
    press(KEY_ENTER);
    settle();
    CHECK(book->reading == 0 && strcmp(book->title, "One") == 0 &&
          color_at(WIDTH / 2, HEIGHT / 2, GREEN));
    press(KEY_BACK);
    press(KEY_BACK);
    settle();
    press(KEY_RIGHT);
    press(KEY_UP);
    press(KEY_DOWN); // and back to the covers
    press(KEY_ENTER);
    settle();
    CHECK(book->title && book->reading < 0);

    // After the end of a chapter comes the next one, if there is one.
    read_pages("Two", 0, 2); // on from the second page
    CHECK(recent_count() == 2 && strcmp(recent_manga(0), "Two") == 0);
    click_at(card_x, card_y);
    settle();
    CHECK(book->reading == 1 && color_at(WIDTH / 2, HEIGHT / 2, YELLOW));
    press(KEY_BACK);
    settle();
    CHECK(recent_count() == 1 && strcmp(recent_manga(0), "One") == 0);
    read_pages("Three", 0, 1);
    CHECK(recent_count() == 1);
    write_picture(inside(books, "Three/Chapter 2"), "1.bmp", PINK); // it goes on
    CHECK(recent_count() == 2 && strcmp(recent_manga(0), "Three") == 0);

    // What is gone is not there either, also if the database does not know.
    app_remove("One", NULL);
    WAIT_FOR(!library_find("One"))
    CHECK(recent_count() == 1);
    char *from = fs_join(books, "Three"), *to = fs_join(root, "three");
    CHECK(fs_rename(from, to));
    free(from);
    free(to);
    press(KEY_F5);
    settle();
    CHECK(recent_count() == 0);
    app_stop();
}

// Is the cover of the first manga in the grid in the last frame, however faint?
static bool grid_shows(void)
{
    const Image *cover = &library_update()->manga[0].cover;
    bool found = false;
    for (int i = 0; i < list.count; i++)
        found = found || (list.quads[i].image == cover && list.quads[i].h > 150);
    return found;
}

// A database that takes its time. The covers should not show before it is known whether there
// is a row above them, but not wait forever either.
static void test_late_recent(const char *root)
{
    char books[100];
    snprintf(books, sizeof books, "%s/late", root);
    for (int i = 1; i <= 3; i++) {
        char page[10];
        snprintf(page, sizeof page, "%d.bmp", i);
        write_picture(inside(books, "One/Chapter 1"), page, GREEN);
    }
    app_start(books);
    settle();
    read_pages("One", 0, 2);
    app_stop();

    char *folder = fs_data_dir(), *path = fs_join(folder, "library.db");
    for (int forever = 0; forever < 2; forever++) {
        sqlite3 *db; // keeps others out
        CHECK(sqlite3_open(path, &db) == SQLITE_OK);
        CHECK(sqlite3_exec(db, "PRAGMA locking_mode = EXCLUSIVE; BEGIN IMMEDIATE; COMMIT", NULL,
                           NULL, NULL) == SQLITE_OK);
        library_view_reset();
        app_start(books);
        WAIT_FOR(library_update()->count == 1)
        draw(); // asks for the cover
        for (int i = 0; library_update()->manga[0].state != MANGA_LOADED; i++) {
            CHECK(i < 20000);
            SLEEP_MS(1);
        }
        for (int i = 0; i < 10; i++) { // less than it waits; each is 16 ms
            draw();
            CHECK(!grid_shows());
        }
        for (int i = 0; forever && i < 10; i++)
            draw();
        CHECK(store_is_loading_recent() && grid_shows() == forever);
        sqlite3_close(db);
        for (int i = 0; store_is_loading_recent(); i++) {
            CHECK(i < 20000);
            SLEEP_MS(1);
        }
        draw(); // both together
        CHECK(grid_shows() && recent_update(library_update(), WIDTH) == 1);
        app_stop();
    }
    free(path);
    free(folder);
}

static void test_sidebar(const char *root)
{
    char books[100];
    snprintf(books, sizeof books, "%s/sidebar", root);
    write_picture(inside(books, "One/Chapter 1"), "1.bmp", RED);
    app_start(books);
    settle();
    Book *book = book_update();
    CHECK(sidebar_item() == SIDE_LIBRARY);
    click_sidebar(SIDE_SEARCH);
    CHECK(sidebar_item() == SIDE_SEARCH && typing);
    type("one");
    settle();
    click_at(300, 196); // what is there of it
    settle();
    CHECK(book->title && sidebar_item() == SIDE_SEARCH);
    click_sidebar(SIDE_SEARCH); // back to the search, not to where the click is on the screen
    CHECK(!book->title && typing && sidebar_item() == SIDE_SEARCH);
    click_sidebar(SIDE_SETTINGS);
    CHECK(sidebar_item() == SIDE_SETTINGS && typing);
    click_sidebar(SIDE_LIBRARY);
    CHECK(sidebar_item() == SIDE_LIBRARY && !typing);
    open_manga("One");
    CHECK(sidebar_item() == SIDE_LIBRARY);
    click_sidebar(SIDE_LIBRARY);
    CHECK(!book->title && sidebar_item() == SIDE_LIBRARY);

    // A click there closes an open menu and does nothing else.
    press(KEY_L);
    settle();
    CHECK(ui_menu_is_open());
    click_sidebar(SIDE_SETTINGS);
    CHECK(!ui_menu_is_open() && sidebar_item() == SIDE_LIBRARY);

    // The page gets the whole window.
    open_manga("One");
    press(KEY_HOME);
    press(KEY_ENTER);
    settle();
    CHECK(book->reading == 0 && list.width == WIDTH);
    press(KEY_BACK);
    settle();
    CHECK(list.width == WIDTH + SIDEBAR);
    app_stop();
}

// A tag as the library has it, with these manga and no others.
static bool tag_has(const char *name, int count, const char *first, const char *last)
{
    const Tag *tag = tags_find(name);
    const Library *library = library_update();
    return tag && tag->count == count &&
           strcmp(library->manga[tag->manga[0]].title, first) == 0 &&
           strcmp(library->manga[tag->manga[count - 1]].title, last) == 0;
}

// The database answers when it has the time.
static bool tags_arrived(void)
{
    tags_update();
    return tags_ready();
}

static void test_tags(const char *root)
{
    char books[100];
    snprintf(books, sizeof books, "%s/tags", root);
    write_picture(inside(books, "One/Chapter 1"), "1.bmp", RED);
    write_picture(inside(books, "Two/Chapter 1"), "1.bmp", GREEN);
    write_picture(inside(books, "Zed/Chapter 1"), "1.bmp", BLUE);
    app_start(books);
    settle();
    Book *book = book_update();
    int count;

    // There are none yet.
    press(KEY_T);
    WAIT_FOR(tags_arrived())
    settle();
    tags_list(&count);
    CHECK(sidebar_item() == SIDE_TAGS && tags_ready() && count == 0);
    press(KEY_DOWN);
    press(KEY_ENTER);
    press(KEY_BACK);
    settle();
    CHECK(sidebar_item() == SIDE_LIBRARY && on_screen(RED));

    // More than fit in two rows. Those that differ in capitals only are the same.
    static const SiteChapter chapter[] = {{"t/1", "", "", "en", 1, -1}};
    static const char *const many[] = {"Romance", "Action", "Comedy", "Drama", "Fantasy",
        "Slice of Life", "Girls' Love", "School Life", "Supernatural", "Martial Arts",
        "Historical", "Magic", "Monsters", "Survival", "Adventure", "Award Winning",
        "Psychological", "Zombies", "Time Travel", "Reincarnation", "Post-Apocalyptic"};
    static const char *const few[] = {"action", "Drama"};
    store_sync("One", &(SiteManga){"Site A", "https://a.example/t1", many, 21, chapter, 1, NULL, 0, NULL, {0}},
               false);
    store_sync("One", &(SiteManga){"Site B", "https://b.example/t1", few, 2, chapter, 1, NULL, 0, NULL, {0}},
               false);
    store_sync("Zed", &(SiteManga){"Site A", "https://a.example/t2", few, 2, chapter, 1, NULL, 0, NULL, {0}},
               false);
    tags_changed();
    WAIT_FOR(tags_arrived())
    click_sidebar(SIDE_TAGS);
    const Tag *tags = tags_list(&count);
    CHECK(count == 21 && strcmp(tags[0].name, "Action") == 0 &&
          strcmp(tags[20].name, "Zombies") == 0);
    CHECK(tag_has("Action", 2, "One", "Zed") && tag_has("DRAMA", 2, "One", "Zed") &&
          tag_has("Magic", 1, "One", "One") && !tags_find("Mag") && !tags_find(""));

    // The first of them. Only the manga that have it are there, with their covers.
    click_at(100, 107);
    settle();
    CHECK(strcmp(library_view_tag(), "Action") == 0 && sidebar_item() == SIDE_TAGS);
    CHECK(on_screen(RED) && on_screen(BLUE) && !on_screen(GREEN));
    CHECK(!library_find("Two")->cover.width);
    click_at(270, 236); // the second
    settle();
    CHECK(book->title && strcmp(book->title, "Zed") == 0 && sidebar_item() == SIDE_TAGS);
    CHECK(strcmp(app_manga_is_from(), "Action") == 0);
    press(KEY_BACK);
    settle();
    CHECK(!book->title && on_screen(RED) && on_screen(BLUE) && !on_screen(GREEN));

    // With the keys, and back to all tags.
    press(KEY_HOME);
    press(KEY_RIGHT);
    press(KEY_RIGHT);
    press(KEY_RIGHT); // there is no third
    press(KEY_ENTER);
    settle();
    CHECK(book->title && strcmp(book->title, "Zed") == 0);
    click_at(50, 39); // the way back
    settle();
    CHECK(!book->title && on_screen(BLUE));
    click_at(50, 39);
    settle();
    CHECK(sidebar_item() == SIDE_TAGS && !on_screen(BLUE) && !on_screen(RED));
    press(KEY_END);
    press(KEY_ENTER);
    settle();
    CHECK(strcmp(library_view_tag(), "Zombies") == 0 && on_screen(RED) && !on_screen(BLUE));
    click_sidebar(SIDE_TAGS); // also from one tag to all
    CHECK(sidebar_item() == SIDE_TAGS && !on_screen(RED));
    click_sidebar(SIDE_LIBRARY);
    CHECK(on_screen(RED) && on_screen(GREEN) && on_screen(BLUE));

    // Those above the chapters. The rest shows after a click on their number.
    open_manga("Zed");
    click_at(310, 163);
    settle();
    CHECK(!book->title && strcmp(library_view_tag(), "Action") == 0 && on_screen(RED));
    open_manga("One");
    Quad last = {0}; // in the second row
    for (int i = 0; i < list.count; i++)
        if (list.quads[i].h == 26 && list.quads[i].y == 150 + 32 && list.quads[i].x > last.x)
            last = list.quads[i];
    int before = list.count;
    CHECK(last.w > 0);
    click_at(last.x + last.w / 2 - (float)side(), last.y + 13);
    settle();
    CHECK(book->title && list.count > before);
    click_at(290, 163);
    settle();
    CHECK(!book->title && strcmp(library_view_tag(), "Action") == 0);

    // The manga move when there are others, and the tag still has the same ones.
    press(KEY_HOME);
    press(KEY_RIGHT);
    press(KEY_RIGHT); // Zed
    write_picture(inside(books, "Alpha/Chapter 1"), "1.bmp", GREEN);
    library_rescan();
    settle();
    CHECK(library_update()->count == 4 && tag_has("Action", 2, "One", "Zed"));
    CHECK(on_screen(RED) && on_screen(BLUE) && !on_screen(GREEN));
    press(KEY_ENTER);
    settle();
    CHECK(book->title && strcmp(book->title, "Zed") == 0);

    // One that is deleted leaves its tags, and those that nothing else has.
    app_remove("Zed", NULL);
    CHECK(!book->title);
    WAIT_FOR(!library_find("Zed"))
    settle();
    CHECK(sidebar_item() == SIDE_TAGS && tag_has("Action", 1, "One", "One"));
    CHECK(on_screen(RED) && !on_screen(BLUE));
    open_manga("One");
    app_remove_source(0);
    WAIT_FOR(tags_arrived())
    settle();
    CHECK(tag_has("Action", 1, "One", "One") && !tags_find("Magic"));
    app_remove_source(0);
    WAIT_FOR(tags_arrived())
    CHECK(!tags_find("Action"));
    press(KEY_BACK);
    settle();
    CHECK(!book->title && !on_screen(RED)); // it says that there is nothing
    press(KEY_ENTER);
    press(KEY_DOWN);
    press(KEY_BACK);
    press(KEY_BACK);
    settle();
    CHECK(sidebar_item() == SIDE_LIBRARY && on_screen(RED));
    app_stop();
}

// Moving the pointer where there is nothing to point at changes nothing. Not for the reader,
// where it brings up the bar.
static void check_quiet_pointer(float x, float y)
{
    point_at(x, y);
    settle();
    const int count = list.count;
    Quad *before = malloc((size_t)count * sizeof *before);
    CHECK(count && before);
    memcpy(before, list.quads, (size_t)count * sizeof *before);
    point_at(x + 3, y + 2);
    draw();
    CHECK(list.count == count);
    for (int i = 0; i < count; i++)
        CHECK(draw_same_quad(&before[i], &list.quads[i]));
    free(before);
}

// No frames are drawn while nothing on screen changes, even if something is going to.
static void test_quiet(const char *root)
{
    char books[100];
    snprintf(books, sizeof books, "%s/quiet", root);
    write_picture(inside(books, "One/Chapter 1"), "1.bmp", RED);
    write_picture(inside(books, "One/Chapter 1"), "2.bmp", GREEN);
    app_start(books);
    settle();
    CHECK(frames_needed() <= 0);
    check_quiet_pointer(WIDTH / 2, HEIGHT - 60);

    // A message stays for four seconds, then fades for one.
    uint64_t start = plat_now_ns();
    ui_say("Something has happened", false);
    redraw = false;
    draw();
    CHECK(!redraw && redraw_at > plat_now_ns() + 3900000000u);
    int frames = frames_needed();
    CHECK(frames > 40 && frames < 70);
    CHECK(plat_now_ns() - start > 5000000000u && plat_now_ns() - start < 5300000000u);
    ui_say("This one stays", true);
    CHECK(frames_needed() <= 2 && !redraw_at);
    ui_say("", false);
    settle();

    open_manga("One");
    check_quiet_pointer(WIDTH / 2, HEIGHT - 60);
    press(KEY_HOME);
    press(KEY_ENTER);
    press(KEY_1);
    press(KEY_HOME);
    settle();
    press(KEY_RIGHT); // the page number shows for a moment
    redraw = false;
    draw();
    CHECK(!redraw && redraw_at > plat_now_ns());
    frames = frames_needed();
    CHECK(frames > 25 && frames < 55);

    // The panels with the buttons stay for as long as the pointer is on one.
    const int button_x = 40, button_y = 20;
    point_at(button_x, button_y);
    CHECK(frames_needed() < 55 && !redraw_at); // the page number fades
    pass_time(60000000000u);
    app_event(&(Event){.type = EVENT_POINTER_LEFT});
    redraw = false;
    draw();
    render();
    CHECK(!redraw && redraw_at > plat_now_ns() && !color_at(30, 14, list.background));
    settle();
    CHECK(color_at(30, 14, list.background)); // gone
    CHECK(book_update()->reading == 0);
    point_at(button_x, button_y);
    settle();
    pass_time(60000000000u);
    click_at(button_x, button_y);
    settle();
    CHECK(book_update()->reading < 0 && book_update()->title);
    app_event(&(Event){.type = EVENT_POINTER_LEFT});
    app_stop();
}

// Where the first page on screen starts.
static float page_top(void)
{
    for (int i = 0; i < list.count; i++)
        if (list.quads[i].kind == QUAD_IMAGE)
            return list.quads[i].y;
    CHECK(!"no page");
    return 0;
}

// The switches in the settings, and what the first one does.
static void test_smooth_scrolling(const char *root)
{
    char books[100];
    snprintf(books, sizeof books, "%s/smooth", root);
    write_picture(inside(books, "One/Chapter 1"), "1.bmp", RED);
    write_picture(inside(books, "One/Chapter 1"), "2.bmp", GREEN);
    write_picture(inside(books, "One/Chapter 2"), "1.bmp", BLUE);
    app_start(books);
    settle();

    press(KEY_S);
    settle();
    CHECK(!settings_get()->smooth_scrolling && strcmp(settings_get()->language, "en") == 0);
    click_at(300, 309); // the language, first by hand
    settle();
    CHECK(ui_menu_is_open());
    type("x"); // not meant for the box
    press(KEY_DOWN);
    press(KEY_ENTER);
    settle();
    CHECK(!ui_menu_is_open() && strcmp(settings_get()->language, "en") != 0);
    type(" ");
    settle();
    CHECK(ui_menu_is_open());
    press(KEY_UP);
    press(KEY_ENTER);
    settle();
    CHECK(!ui_menu_is_open() && strcmp(settings_get()->language, "en") == 0);
    click_at(300, 441); // looking for new chapters, which is off in these tests, and...
    settle();
    CHECK(!settings_get()->no_updates && color_at(815, 441, 0x7C9CFF));
    click_at(300, 441);
    settle();
    press(KEY_DOWN); // ...downloading them
    press(KEY_ENTER);
    settle();
    CHECK(settings_get()->no_updates && settings_get()->fetch_new);
    press(KEY_ENTER);
    settle();
    CHECK(!settings_get()->fetch_new && !settings_get()->smooth_scrolling);
    click_at(300, 633);
    settle();
    CHECK(settings_get()->smooth_scrolling && color_at(815, 633, 0x7C9CFF));
    press(KEY_ENTER); // now it has the keyboard
    settle();
    CHECK(!settings_get()->smooth_scrolling && typing);
    type(" ");
    settle();
    CHECK(settings_get()->smooth_scrolling);
    press(KEY_UP); // to the folder, where Enter would choose what is in the box
    press(KEY_UP);
    type("x");
    for (int i = 0; i < 4; i++)
        press(KEY_DOWN);
    press(KEY_ENTER);
    settle();
    CHECK(!settings_get()->smooth_scrolling && typing);
    type("y"); // back to the box
    press(KEY_ENTER);
    settle();
    CHECK(!settings_get()->smooth_scrolling && typing);
    for (int i = 0; i < 4; i++)
        press(KEY_DOWN);
    press(KEY_ENTER);
    settle();
    press(KEY_BACK);
    settle();
    CHECK(settings_get()->smooth_scrolling && !typing);
    press(KEY_S);
    for (int i = 0; i < 5; i++)
        press(KEY_DOWN);
    press(KEY_ENTER);
    settle();
    CHECK(settings_get()->whole_chapter && settings_get()->smooth_scrolling);
    press(KEY_ENTER);
    settle();
    CHECK(!settings_get()->whole_chapter);
    press(KEY_BACK);
    settle();

    open_manga("One");
    press(KEY_HOME);
    press(KEY_ENTER);
    press(KEY_3);
    press(KEY_HOME);
    settle();
    CHECK(page_top() == 0);
    // Pressed for a moment, one step.
    const Event let_go = {.type = EVENT_KEY_RELEASE, .key = KEY_DOWN};
    press(KEY_DOWN);
    app_event(&let_go);
    settle();
    CHECK(page_top() == -120);
    // Held, it goes at the same speed from start to end, however often the key repeats.
    pass_time(1000000000);
    press(KEY_DOWN);
    float before = page_top();
    for (int i = 0; i < 30; i++) {
        redraw = false;
        draw();
        float moved = before - page_top();
        CHECK(redraw && moved > 18 && moved < 26);
        before = page_top();
        if (i > 10 && i % 3 == 0)
            press(KEY_DOWN);
    }
    // Then it gets slower and stops.
    app_event(&let_go);
    float speed = 26, end = before;
    for (int i = 0; i < 100; i++) {
        draw();
        float moved = before - page_top();
        CHECK(moved >= 0 && moved <= speed + 1);
        speed = moved;
        before = page_top();
    }
    CHECK(speed == 0 && end - before > 100 && end - before < 140);
    // It stops at the end of the chapter, and only the next press goes on from there.
    press(KEY_DOWN);
    for (int i = 0; i < 200; i++) {
        draw();
        press(KEY_DOWN);
    }
    settle();
    CHECK(book_update()->reading == 0 && color_at(450, 690, GREEN));
    app_event(&(Event){.type = EVENT_KEY_RELEASE}); // the window has lost the keyboard
    pass_time(1000000000);
    press(KEY_DOWN);
    app_event(&let_go);
    settle();
    CHECK(book_update()->reading == 1 && color_at(450, 350, BLUE));
    press(KEY_BACK);
    settle();
    Settings settings = *settings_get();
    settings.smooth_scrolling = false;
    settings_set(settings);
    app_stop();
}

static void write_config(const char *name, const char *text)
{
    char *folder = fs_config_dir(), *path = fs_join(folder, name);
    if (text)
        CHECK(fs_write(path, text, strlen(text)));
    else
        remove(path);
    free(path);
    free(folder);
}

// Waits until a change to the files is noticed.
static void wait_for_config(void)
{
    settle();
    for (int i = 0; i < 1000; i++) {
        mutex_lock(&wake_lock);
        bool news = woken;
        mutex_unlock(&wake_lock);
        if (news)
            break;
        SLEEP_MS(10);
    }
    settle();
}

static bool has_error(int index, const char *words)
{
    return config_error(index) && strstr(config_error(index), words);
}

static void test_config(const char *root)
{
    char books[100];
    snprintf(books, sizeof books, "%s/config-books", root);
    write_picture(inside(books, "One/Chapter 1"), "1.bmp", RED);
    char *folder = fs_config_dir(), *themes = fs_join(folder, "themes");
    fs_make_dirs(themes);
    free(themes);
    free(folder);
    app_start(books);
    settle();
    CHECK(strcmp(config_theme(), "Dark") == 0 && !config_picks_theme() && !config_error(0));
    CHECK(memcmp(&theme, &theme_usual, sizeof theme) == 0 && on_screen(0x101013));

    // It is there as soon as it is saved. What is not set follows what is.
    write_config("config", "\xEF\xBB\xBF# mine\r\n\r\n background=#203040 # as a comment\r\n"
                           "accent = \"#f80\"\ncover-gap = 7.5\nshade = 01020304");
    wait_for_config();
    CHECK(!config_error(0) && on_screen(0x203040));
    CHECK(theme.background == 0xFF203040 && theme.accent == 0xFFFF8800);
    CHECK(theme.cover_gap == 7.5f && theme.shade == 0x04010203);
    CHECK(theme.card == theme_mix(0xFF203040, theme_usual.text, 65));
    CHECK(theme.text_normal != theme_usual.text_normal && theme.error == theme_usual.error);
    CHECK(theme.accent_text == theme.background);

    // Mistakes do not stop the rest.
    write_config("config", "acent = #ffffff\nnonsense\naccent = red\ncover-size = 1000\n"
                           "cover-gap = 1x\nsidebar-size = small\ntext = #12345678\n"
                           "corner-radius =\nsidebar-side = right\n");
    wait_for_config();
    CHECK(has_error(0, "line 1: acent") && has_error(1, "line 2") && has_error(2, "line 3"));
    CHECK(has_error(3, "from 80 to 400") && has_error(4, "line 5") && has_error(5, "hidden"));
    CHECK(has_error(6, "line 7") && has_error(7, "line 8") && !config_error(8));
    CHECK(theme.sidebar_right && theme.accent == theme_usual.accent);

    // The bar on the other side, or none.
    CHECK(near_color(window[(18 + 5) * list.width + WIDTH + 12], 0x222228));
    app_event(&(Event){.type = EVENT_CLICK, .x = WIDTH + 30, .y = 18 + 62 * SIDE_SETTINGS + 30});
    settle();
    CHECK(typing);
    press(KEY_BACK);
    write_config("config", "sidebar-size = hidden\n");
    wait_for_config();
    CHECK(!theme.sidebar_right && sidebar_width(&list) == 0 && sidebar_item() < 0);

    // Themes: built in, from a file, and missing. The config file goes on top.
    write_config("config", "theme = Light\ntext = #000000\n");
    wait_for_config();
    CHECK(config_picks_theme() && strcmp(config_theme(), "Light") == 0 && !config_error(0));
    CHECK(theme.background == 0xFFF7F7F9 && theme.text == 0xFF000000);
    CHECK(theme.panel >= theme.background && theme_contrast(theme.error, theme.background) >= 3);
    write_config("themes/My own", "background = #102030\ntheme = Light\ntext = #ffffff\n");
    write_config("config", "theme = My own\ntext = #eeeeee\n");
    wait_for_config();
    CHECK(theme.background == 0xFF102030 && theme.text == 0xFFEEEEEE);
    CHECK(has_error(0, "themes/My own, line 2") && !config_error(1));
    write_config("themes/My own", "background = #102031\n");
    wait_for_config();
    CHECK(theme.background == 0xFF102031 && !config_error(0));
    write_config("config", "theme = ../config\naccent = #ffffff\n");
    wait_for_config();
    CHECK(has_error(0, "no such theme") && theme.accent == 0xFFFFFFFF);
    write_config("config", NULL);
    wait_for_config();
    CHECK(memcmp(&theme, &theme_usual, sizeof theme) == 0 && !config_error(0));

    // Chosen in the settings, and remembered.
    FsList names;
    CHECK(config_themes(&names) && names.count == built_in_theme_count + (MAC ? 1 : -1));
    CHECK(strcmp(names.entries[names.count - 1].name, "My own") == 0);
    fs_list_free(&names);
    write_config("themes/My own", "background = #ABCDEF\nnonsense\n");
    Theme looks = config_preview("My own");
    CHECK(looks.background == 0xFFABCDEF && theme.background == theme_usual.background);
    CHECK(config_preview("Light").background == 0xFFF7F7F9 && !config_error(0));
    press(KEY_S);
    for (int i = 0; i < 6; i++)
        press(KEY_DOWN);
    settle();
    CHECK(on_screen(0xABCDEF) && on_screen(0xF7F7F9)); // pictures of them
    press(KEY_LEFT); // there is none before the first
    settle();
    CHECK(strcmp(config_theme(), "Dark") == 0);
    press(KEY_RIGHT);
    settle();
    CHECK(strcmp(config_theme(), "Light") == 0 && list.background == 0xFFF7F7F9);
    int x = 0, y = 0; // that of "My own"
    for (int i = 0; i < WIDTH * HEIGHT; i++)
        if ((pixels[i] & 0xFFFFFF) == 0xABCDEF) {
            x = i % WIDTH;
            y = i / WIDTH;
        }
    pass_time(2000000000);
    click_at((float)x, (float)y);
    settle();
    CHECK(strcmp(config_theme(), "My own") == 0 && list.background == 0xFFABCDEF);
    CHECK(has_error(0, "themes/My own, line 2"));
    for (int i = 0; i < 20; i++)
        press(KEY_LEFT);
    press(KEY_RIGHT);
    settle();
    CHECK(strcmp(config_theme(), "Light") == 0 && on_screen(0xF7F7F9));
    app_stop();
    app_start(books);
    settle();
    CHECK(strcmp(config_theme(), "Light") == 0 && on_screen(0xF7F7F9));

    // The file that the last row makes changes nothing.
    press(KEY_S);
    for (int i = 0; i < 7; i++)
        press(KEY_DOWN);
    press(KEY_ENTER);
    wait_for_config();
    char *text = config_template();
    folder = fs_config_dir();
    char *path = fs_join(folder, "config");
    size_t size = 0;
    char *file = (char *)fs_read(path, 20000, &size);
    CHECK(text && file && size == strlen(text) && memcmp(text, file, size) == 0);
    CHECK(size < 15000 && !config_picks_theme() && !config_error(0));
    free(file);
    free(path);
    free(folder);
    // And what it says about the options is so: with all of them the app looks as usual.
    for (char *line = text; line; line = strchr(line + 1, '\n')) {
        line += *line == '\n';
        size_t name = strncmp(line, "# ", 2) ? 0 : strspn(line + 2, "abcdefghijklmnopqrstuvwxyz-");
        if (name && strncmp(line + 2 + name, " = ", 3) == 0)
            line[0] = ' ';
    }
    write_config("config", text);
    free(text);
    wait_for_config();
    CHECK(config_picks_theme() && !config_error(0));
    CHECK(memcmp(&theme, &theme_usual, sizeof theme) == 0);
    CHECK(config_check(stdout));
    // A file that is there is never written to, also if it has come just now.
    write_config("config", NULL);
    wait_for_config();
    app_show_settings();
    write_config("config", "theme = Rose\n");
    for (int i = 0; i < 7; i++)
        press(KEY_DOWN);
    press(KEY_ENTER);
    wait_for_config();
    CHECK(config_picks_theme() && strcmp(config_theme(), "Rose") == 0);
    write_config("config", NULL);
    Settings settings = *settings_get();
    settings.theme[0] = 0;
    settings_set(settings);
    app_stop();
}

static int glass_count(void)
{
    int count = 0;
    for (int i = 0; i < list.count; i++)
        count += list.quads[i].kind == QUAD_GLASS;
    return count;
}

static void test_glass(const char *root)
{
    // The renderer: what is behind it shows, blurred, and only inside of it.
    enum { SIZE = 200 };
    static uint32_t drawing[SIZE * SIZE];
#define DRAWN(x, y) drawing[(y) * SIZE + (x)]
    DrawList small = {.width = SIZE, .height = SIZE, .scale = 1, .background = 0x202020};
    draw_quad(&small, (Quad){.x = 100, .w = 100, .h = SIZE, .color = 0xFFE0E0E0});
    draw_quad(&small, (Quad){.x = 20, .y = 20, .w = 160, .h = 160, .radius = 20,
                             .color = 0x00000000, .kind = QUAD_GLASS, .v = 1});
    cpu_render(&small, drawing, SIZE);
    CHECK(near_color(DRAWN(5, 100), 0x202020) && near_color(DRAWN(195, 100), 0xE0E0E0));
    CHECK(near_color(DRAWN(21, 21), 0x202020)); // the corner is round
    CHECK(near_color(DRAWN(35, 100), 0x202020) && near_color(DRAWN(165, 100), 0xE0E0E0));
    CHECK(near_color(DRAWN(100, 100), 0x808080));
    small.quads[1].color = 0xFF406080; // hides everything
    cpu_render(&small, drawing, SIZE);
    CHECK(near_color(DRAWN(35, 100), 0x406080) && near_color(DRAWN(165, 100), 0x406080));
    small.quads[1].v = 0; // is not there
    cpu_render(&small, drawing, SIZE);
    CHECK(near_color(DRAWN(35, 100), 0x202020) && near_color(DRAWN(99, 100), 0x202020));
    small.quads[1] = (Quad){.w = 80, .h = SIZE, .kind = QUAD_GLASS, .u = 1, .v = 1};
    cpu_render(&small, drawing, SIZE); // mirrored: 80 to 160 is next to it
    CHECK(near_color(DRAWN(20, 100), 0xE0E0E0) && (DRAWN(75, 100) & 255) < 0x70);
    // Partly, or all, outside of the window.
    for (int i = -3; i < 6; i++) {
        small.quads[1] = (Quad){.x = (float)i * 50, .y = (float)i * 60 - 20, .w = 70, .h = 90,
                                .radius = 12, .kind = QUAD_GLASS, .v = 1};
        small.quads[1].u = (float)((i + 3) % 3 - 1);
        cpu_render(&small, drawing, SIZE);
    }
#undef DRAWN
    draw_list_free(&small);

    char books[100];
    snprintf(books, sizeof books, "%s/glass", root);
    write_picture(inside(books, "One/Chapter 1"), "1.bmp", RED);
    app_start(books);
    settle();
    CHECK(glass_count() == 0);
    static const char *const looks[] = {"theme = Glass\n",
                                        "theme = Light Glass\nsidebar-side = right\n"};
    for (int i = 0; i < 2; i++) {
        write_config("config", looks[i]);
        wait_for_config();
        CHECK(!config_error(0) && config_check(stdout) && glass_count() == 1);
        CHECK(sidebar_width(&list) == SIDEBAR + 10);
        press(KEY_L);
        settle();
        CHECK(ui_menu_is_open() && glass_count() == 2);
        press(KEY_BACK);
        // The items are where they are drawn.
        float x = i ? WIDTH + SIDEBAR - 45 : 45;
        pass_time(1000000000);
        app_event(&(Event){.type = EVENT_CLICK, .x = x, .y = 18 + 62 * SIDE_SETTINGS + 30});
        settle();
        CHECK(typing);
        press(KEY_BACK);
        settle();
    }
    write_config("config", "panel-style = glass\nglass-tint = 20\n");
    wait_for_config();
    CHECK(config_check(stdout)); // hard to read, but not wrong
    write_config("config", NULL);
    wait_for_config();
    CHECK(glass_count() == 0);
    app_stop();
}

// Which frames the window does not have to draw, because they would look the same.
static void test_last_frame(void)
{
    LastFrame last = {0};
    while (image_next_dead_texture()) { // of other tests
    }
    GlyphAtlas atlas = {.size = 64, .dirty_top = 10, .dirty_bottom = 20};
    Image image = {.width = 1, .height = 1, .pixels = calloc(1, 4)}, other = {.texture = 8};
    DrawList small = {.width = 200, .height = 100, .scale = 1, .glyphs = &atlas};
    draw_quad(&small, (Quad){.w = 20, .h = 20, .color = 0xFF102030});
    draw_quad(&small, (Quad){.w = 9, .h = 9, .kind = QUAD_IMAGE, .image = &image});
#define SAME last_frame_is(&last, &small)
    // Letters and pictures have to get to the GPU first, which the renderer does.
    CHECK(!SAME);
    last_frame_set(&last, &small);
    CHECK(!SAME);
    atlas.dirty_top = atlas.dirty_bottom = 0;
    CHECK(!SAME);
    free(image.pixels);
    image.pixels = NULL;
    image.texture = 7;
    CHECK(!SAME); // there was no picture yet
    last_frame_set(&last, &small);
    CHECK(SAME && SAME);

    small.quads[0].color++;
    CHECK(!SAME);
    small.quads[0].color--;
    small.quads[1].x += 0.5f;
    CHECK(!SAME);
    small.quads[1].x -= 0.5f;
    small.width++;
    CHECK(!SAME);
    small.width--;
    small.scale = 2;
    CHECK(!SAME);
    small.scale = 1;
    small.background = 1;
    CHECK(!SAME);
    small.background = 0;
    small.count = 1;
    CHECK(!SAME);
    small.count = 2;
    image.texture = 9; // another picture in the same place
    CHECK(!SAME);
    image.texture = 7;
    atlas.dirty_bottom = 1;
    CHECK(!SAME);
    atlas.dirty_bottom = 0;
    CHECK(SAME);
    // The GPU has something to do that does not show.
    image_free(&other);
    CHECK(!SAME && image_next_dead_texture() == 8 && SAME);
    other.pixels = calloc(1, 4);
    draw_prepare(&small, &other);
    CHECK(!SAME);
    small.upcoming_count = 0;
    CHECK(SAME);
    last_frame_forget(&last);
    CHECK(!SAME);
#undef SAME
    image_free(&other);
    last_frame_free(&last);
    draw_list_free(&small);
}

// How the window cuts a frame for glass that the system draws.
static void test_system_glass(const char *root)
{
    static GlassLayers cut;
    DrawList small = {.width = 200, .height = 100, .scale = 1, .background = 0x202020};
    CHECK(glass_split(&cut, &small) && cut.count == 0 && cut.below.count == 0);
    draw_quad(&small, (Quad){.w = 200, .h = 50, .color = 0xFFE0E0E0});
    draw_quad(&small, (Quad){.w = 200, .h = 20, .color = 0x80102030, .kind = QUAD_GLASS, .v = 1});
    draw_quad(&small, (Quad){.x = 10.5f, .y = 5, .w = 30, .h = 10, .color = 0xFFFFFFFF});
    draw_quad(&small, (Quad){.x = 90, .y = 2, .w = 5, .h = 5, .color = 0x00FFFFFF}); // unseen
    draw_quad(&small, (Quad){.y = 10, .w = 40, .h = 80, .color = 0x80405060, .kind = QUAD_GLASS,
                             .u = 1, .v = 1});
    draw_quad(&small, (Quad){.x = -5, .y = 80, .w = 20, .h = 40, .color = 0xFF00FF00});
    draw_quad(&small, (Quad){.x = 50, .w = 9, .h = 9, .kind = QUAD_GLASS, .v = 1});
    CHECK(glass_split(&cut, &small) && cut.count == 3);
    // Below all glass are what came before it, and the reflection for the second one.
    CHECK(cut.below.count == 2 && cut.below.quads[0].color == 0xFFE0E0E0);
    CHECK(cut.below.quads[1].kind == QUAD_GLASS && cut.below.quads[1].color == 0x405060 &&
          cut.below.quads[1].u == 1 && cut.below.width == 200 && cut.below.background == 0x202020);
    const GlassLayer *l = cut.layers;
    CHECK(l[0].glass.color == 0x80102030 && l[0].on_top.count == 2);
    CHECK(l[0].x == 9 && l[0].y == 4 && l[0].w == 33 && l[0].h == 12); // with smooth edges
    CHECK(l[1].on_top.count == 1 && l[1].on_top.quads[0].color == 0xFF00FF00);
    CHECK(l[1].x == 0 && l[1].y == 79 && l[1].w == 16 && l[1].h == 21); // cut at the window
    CHECK(l[2].on_top.count == 0 && l[2].w == 0 && l[2].h == 0);
    CHECK(!l[0].same && !l[1].same && !l[2].same);
    // Only what has changed is drawn again. What is behind the glass does not matter.
    small.quads[0].color = 0xFF000000;
    CHECK(glass_split(&cut, &small) && l[0].same && l[1].same && l[2].same);
    small.quads[2].color = 0xFFFFFF00;
    CHECK(glass_split(&cut, &small) && !l[0].same && l[1].same);
    small.quads[5].x += 1;
    CHECK(glass_split(&cut, &small) && l[0].same && !l[1].same);
    // One is gone for a while: when it is back, it has to be drawn.
    small.count = 4;
    CHECK(glass_split(&cut, &small) && cut.count == 1 && l[0].same);
    small.count = 7;
    CHECK(glass_split(&cut, &small) && cut.count == 3 && l[0].same && !l[1].same);
    // Pictures may be on their way, and an emptied atlas has other letters.
    Image image = {.width = 1, .height = 1};
    small.quads[2].kind = QUAD_IMAGE;
    small.quads[2].image = &image;
    glass_split(&cut, &small);
    CHECK(glass_split(&cut, &small) && !l[0].same && l[1].same);
    GlyphAtlas atlas = {.size = 64, .dirty_top = 10, .dirty_bottom = 20};
    small.glyphs = &atlas;
    CHECK(glass_split(&cut, &small) && l[1].same);
    atlas.dirty_top = 0;
    atlas.dirty_bottom = 64;
    CHECK(glass_split(&cut, &small) && !l[1].same);
    glass_forget(&cut);
    atlas.dirty_bottom = 0;
    CHECK(glass_split(&cut, &small) && !l[1].same);
    while (small.count < 100)
        draw_quad(&small, (Quad){.w = 9, .h = 9, .kind = QUAD_GLASS, .v = 1});
    CHECK(!glass_split(&cut, &small)); // too many
    small.count = 7;
    CHECK(glass_split(&cut, &small) && cut.count == 3 && !l[1].same);
    draw_list_free(&small);

    // What the window is told, by theme and by option.
    char books[100];
    snprintf(books, sizeof books, "%s/system-glass", root);
    write_picture(inside(books, "One/Chapter 1"), "1.bmp", RED);
    app_start(books);
    settle();
    CHECK(list.system_glass == SYSTEM_GLASS_NONE);
    write_config("config", "theme = Glass\n");
    wait_for_config();
    CHECK(glass_count() == 1 && list.system_glass == SYSTEM_GLASS_NONE);
    write_config("config", "theme = Apple Glass\n");
    wait_for_config();
    CHECK(!config_error(0) && config_check(stdout) && glass_count() == 1);
    CHECK(list.system_glass == SYSTEM_GLASS_REGULAR && fabsf(list.system_tint - 0.3f) < 0.001f);
    write_config("config", "theme = Light Apple Glass\napple-glass-style = clear\n"
                           "apple-glass-tint = 55\n");
    wait_for_config();
    CHECK(!config_error(0) && theme.background == 0xFFF7F7F9);
    CHECK(list.system_glass == SYSTEM_GLASS_CLEAR && fabsf(list.system_tint - 0.55f) < 0.001f);
    // A menu over the library: the sidebar comes first, and is not drawn again for it.
    CHECK(glass_split(&cut, &list) && cut.count == 1);
    press(KEY_L);
    settle();
    CHECK(glass_split(&cut, &list) && cut.count == 2 && cut.below.count > 1);
    settle();
    list.glyphs->dirty_top = list.glyphs->dirty_bottom = 0; // as after drawing
    CHECK(glass_split(&cut, &list));
    CHECK(glass_split(&cut, &list) && l[0].same && l[1].same);
    CHECK(l[1].x >= 0 && l[1].x + l[1].w <= list.width && l[1].w < list.width / 2);
    press(KEY_BACK);
    write_config("config", NULL);
    wait_for_config();
    CHECK(list.system_glass == SYSTEM_GLASS_NONE);
    glass_layers_free(&cut);
    app_stop();
}

static void send_event(Event event)
{
    event.x += (float)side();
    app_event(&event);
}

// Moves a finger by this much in 10 steps, with a frame after each. It then rests for a
// while or not before it is lifted.
static void drag_finger(float x, float y, float right, float down, bool rest)
{
    pass_time(1000000000); // not a double click
    touch_down(send_event, 7, x, y, 1);
    for (int i = 1; i <= 10; i++) {
        draw();
        touch_move(send_event, 7, x + right * (float)i / 10, y + down * (float)i / 10);
        touch_move(send_event, 8, 0, 0); // another one, which does not count
    }
    draw();
    if (rest)
        pass_time(200000000);
    touch_up(send_event, 7);
}

static void tap(float x, float y)
{
    pass_time(1000000000);
    touch_down(send_event, 7, x, y, 1);
    draw();
    touch_move(send_event, 7, x + 3, y - 4); // no finger is that steady
    draw();
    touch_up(send_event, 7);
    settle();
}

static void test_touch(const char *root)
{
    const int x = WIDTH / 2, y = HEIGHT / 2;
    char books[100], name[16];
    snprintf(books, sizeof books, "%s/touch", root);
    for (int i = 1; i <= 40; i++) {
        snprintf(name, sizeof name, "Chapter %d", i);
        char folder[150];
        snprintf(folder, sizeof folder, "%s/One/%s", books, name);
        write_picture(folder, "1.bmp", RED);
        write_picture(folder, "2.bmp", GREEN);
        write_picture(folder, "3.bmp", BLUE);
    }
    app_start(books);
    settle();
    tap(100, 200);
    Book *book = book_update();
    CHECK(book->title && book->chapter_count == 40);

    // The list follows the finger from where it is no longer a tap, and stays there.
    CHECK(color_at(100, 200, RED)); // the cover, which moves along or not
    tap(500, FIRST_ROW + 10);
    CHECK(book->reading == 0);
    press(KEY_BACK);
    settle();
    drag_finger(500, 600, 0, -300, true);
    settle();
    CHECK(book->reading < 0);
    // 270: the first tenth was needed to tell. A row is 46 high.
    int moved = 270;
    tap(500, FIRST_ROW + 10);
    int row = book->reading;
    CHECK(row > 0 && row >= moved / 60 && row <= moved / 30);
    press(KEY_BACK);
    settle();
    // A flick goes on by itself, and putting the finger down stops that. It opens nothing.
    drag_finger(500, 600, 0, -300, false);
    for (int i = 0; i < 5; i++) {
        redraw = false;
        draw();
        CHECK(redraw);
    }
    pass_time(400000000);
    tap(500, 400);
    CHECK(book->reading < 0);
    CHECK(frames_needed() <= 3);
    tap(500, 400);
    CHECK(book->reading > row);
    press(KEY_BACK);
    settle();

    // Fingers do not hit the buttons that only show under the pointer, unless a long
    // touch has made them visible.
    drag_finger(500, 100, 0, 550, false);
    drag_finger(500, 100, 0, 550, false);
    settle();
    CHECK(!book->chapters[2].progress.read);
    const float button_x = 820, button_y = FIRST_ROW + 2 * 46;
    pass_time(1000000000);
    touch_down(send_event, 1, button_x, button_y, 1);
    pass_time(700000000);
    touch_up(send_event, 1);
    settle();
    CHECK(book->reading < 0 && !book->chapters[2].progress.read);
    tap(button_x, button_y);
    CHECK(book->reading < 0 && book->chapters[2].progress.read);
    tap(button_x, button_y);
    CHECK(book->reading == 2);

    // Reading: the sides turn the page, by tapping or swiping.
    press(KEY_1);
    press(KEY_HOME);
    settle();
    CHECK(color_at(x, y, RED));
    tap(WIDTH - 100, y);
    CHECK(color_at(x, y, GREEN));
    tap(100, y);
    CHECK(color_at(x, y, RED));
    drag_finger(600, y, -300, 40, true);
    settle();
    CHECK(color_at(x, y, GREEN)); // one page, however far
    drag_finger(300, y, 300, 40, false);
    settle();
    CHECK(color_at(x, y, RED));
    drag_finger(600, y, -40, 0, true); // not far enough
    settle();
    CHECK(color_at(x, y, RED));
    touch_down(send_event, 1, 600, y, 1); // but fast
    for (int i = 1; i <= 2; i++) {
        draw();
        touch_move(send_event, 1, 600 - 25 * (float)i, y);
    }
    touch_up(send_event, 1);
    settle();
    CHECK(color_at(x, y, GREEN));
    press(KEY_D);
    settle();
    drag_finger(300, y, 300, 0, true);
    settle();
    CHECK(color_at(x, y, BLUE));
    press(KEY_D);
    // The panels with the buttons come and go with a tap in the middle.
    tap(x, y);
    pass_time(3000000000u);
    CHECK(color_at(x, y, BLUE));
    touch_down(send_event, 1, x, y, 1);
    touch_up(send_event, 1);
    draw();
    draw();
    render();
    CHECK(!color_at(30, 14, list.background));
    touch_down(send_event, 1, x, y, 1);
    touch_up(send_event, 1);
    for (int i = 0; i < 60; i++)
        draw();
    render();
    CHECK(color_at(30, 14, list.background));

    // The strip follows the finger, and a zoomed page does to all sides.
    press(KEY_3);
    press(KEY_HOME);
    settle();
    drag_finger(x, 600, 0, -400, true);
    settle();
    CHECK(page_top() == -360);
    drag_finger(x, 600, 0, -200, false);
    float before = page_top(), after_flick = before;
    for (int i = 0; i < 10; i++) {
        draw();
        CHECK(page_top() < after_flick);
        after_flick = page_top();
    }
    touch_down(send_event, 7, x, y, 1); // stops it, and does not count as a tap
    touch_up(send_event, 7);
    settle();
    CHECK(fabsf(page_top() - after_flick) < 2);
    press(KEY_1);
    press(KEY_HOME);
    settle();
    for (int i = 0; i < 6; i++)
        press(KEY_ZOOM_IN);
    settle();
    float top = page_top();
    drag_finger(600, 500, -100, -100, true);
    settle();
    CHECK(page_top() == top - 90 && color_at(x, y, RED));
    CHECK(book->reading == 2);
    press(KEY_BACK);
    settle();

    // Taken away by the system: neither a tap nor a flick.
    pass_time(1000000000);
    touch_down(send_event, 1, 500, 400, 1);
    touch_cancel(send_event);
    touch_up(send_event, 1);
    settle();
    CHECK(book->reading < 0);
    app_stop();
}

// Reads the folder of a manga again, while its cover has to stay on screen all the time.
static Manga *reload(const char *title, uint32_t color)
{
    library_reload(title);
    for (int i = 0; library_find(title)->state != MANGA_LOADED; i++) {
        CHECK(i < 10000);
        draw();
        render();
        const Manga *manga = library_find(title);
        CHECK(manga->known && (manga->state == MANGA_LOADED || on_screen(color)));
        SLEEP_MS(1);
    }
    settle();
    return library_find(title);
}

// A cover is only loaded again if it has become another one.
// The page with this number in the last frame, counting those on screen.
static Quad page_quad(int number)
{
    for (int i = 0; i < list.count; i++)
        if (list.quads[i].kind == QUAD_IMAGE && number-- == 0)
            return list.quads[i];
    CHECK(!"no such page");
    return (Quad){0};
}

static bool about(float a, float b) { return fabsf(a - b) < 2.5f; }

static void hold_at(float x, float y)
{
    pass_time(1000000000);
    app_event(&(Event){.type = EVENT_CLICK, .x = x, .y = y});
}

static void let_go(float x, float y)
{
    app_event(&(Event){.type = EVENT_RELEASE, .x = x, .y = y});
}

// Moves there first, because the buttons only show when the pointer moves.
static void click_shown(float x, float y)
{
    point_at(x, y);
    draw();
    click_at(x, y);
    settle();
}

// The buttons of the reader: going to a page, and to another chapter.
static void test_panels(const char *root)
{
    // The knob goes from 204 to 696, over 5 pages, between two buttons.
    const int x = WIDTH / 2, y = HEIGHT / 2, bottom = HEIGHT - 35, back = 155, onward = 745;
    const float second = 327, third = 450, fourth = 573, end = 690;
    static const uint32_t colors[] = {RED, GREEN, BLUE, YELLOW, PINK};
    char books[100], folder[150], name[16];
    snprintf(books, sizeof books, "%s/panels", root);
    for (int i = 1; i <= 30; i++) {
        snprintf(folder, sizeof folder, "%s/One/Chapter %d", books, i);
        fs_make_dirs(folder);
        for (int k = 0; k < 5 && i != 2; k++) { // the second has no pages
            snprintf(name, sizeof name, "%d.bmp", k + 1);
            write_picture(folder, name, colors[k]);
        }
    }
    app_start(books);
    settle();
    open_manga("One");
    Book *book = book_update();
    CHECK(book->chapter_count == 30);
    press(KEY_HOME);
    press(KEY_ENTER);
    press(KEY_1);
    settle();
    CHECK(book->reading == 0 && color_at(x, y, RED));

    // Dragging the knob shows the pages on the way, and nothing is saved before it is let go.
    // The pointer may leave the panel.
    point_at(second, bottom);
    draw();
    hold_at(second, bottom);
    settle();
    CHECK(color_at(x, y, GREEN) && book->chapters[0].progress.page == 0);
    point_at(fourth, y);
    settle();
    CHECK(color_at(x, y, YELLOW) && book->chapters[0].progress.page == 0);
    point_at(0, y);
    settle();
    CHECK(color_at(x, y, RED));
    point_at(third, y);
    let_go(third, y);
    settle();
    CHECK(color_at(x, y, BLUE) && book->chapters[0].progress.page == 2);
    point_at(0, y); // no longer held
    settle();
    CHECK(color_at(x, y, BLUE));
    // At the end this is like the key: the chapter was not read.
    click_shown(end, bottom);
    CHECK(color_at(x, y, PINK) && !book->chapters[0].progress.read);
    // Next to the knob and the buttons nothing happens, and hidden ones do not count.
    click_at(177, bottom);
    settle();
    CHECK(color_at(x, y, PINK) && book->reading == 0);
    app_event(&(Event){.type = EVENT_POINTER_LEFT});
    settle();
    click_at(250, bottom); // the left third of the page
    settle();
    CHECK(color_at(x, y, YELLOW));

    // Mirrored, so that it goes where reading goes. Two pages stay together.
    press(KEY_D);
    settle();
    click_shown(second, bottom);
    CHECK(color_at(x, y, YELLOW));
    click_shown(end, bottom);
    CHECK(color_at(x, y, RED));
    press(KEY_2);
    settle();
    click_shown(second, bottom); // the fourth, which is the second of its pair
    CHECK(color_at(x + 100, y, BLUE) && color_at(x - 100, y, YELLOW));
    click_shown(210, bottom);
    CHECK(on_screen(PINK) && !on_screen(BLUE));
    press(KEY_D);
    press(KEY_1);
    settle();

    // In a strip it is where the window is.
    press(KEY_3);
    settle();
    click_shown(fourth, bottom);
    int down = (1200 * 5 - HEIGHT) * 3 / 4;
    CHECK(fabsf(page_quad(0).y - (float)(1200 * (down / 1200) - down)) < 20);
    click_shown(700, bottom);
    CHECK(color_at(x, 60, PINK) && color_at(x, HEIGHT - 100, PINK));
    CHECK(!book->chapters[0].progress.read);
    press(KEY_1);
    settle();

    // The buttons at its ends go to the other chapters that have pages. Halfway a chapter
    // does not become read, and coming back leads to where we were.
    click_shown(second, bottom);
    click_shown(back, bottom);
    CHECK(book->reading == 0 && color_at(x, y, GREEN)); // there is none before
    click_shown(onward, bottom);
    CHECK(book->reading == 2 && color_at(x, y, RED) && !book->chapters[0].progress.read);
    click_shown(back, bottom);
    CHECK(book->reading == 0 && color_at(x, y, GREEN));
    press(KEY_END);
    settle();
    press(KEY_LEFT);
    press(KEY_RIGHT);
    settle();
    CHECK(book->chapters[0].progress.read);

    // A pointer that just lies there while the keys are used does not keep the panels.
    point_at(second, bottom);
    settle();
    CHECK(!color_at(30, 14, list.background));
    press(KEY_LEFT);
    press(KEY_RIGHT);
    settle();
    CHECK(color_at(30, 14, list.background) && color_at(x, y, PINK));
    point_at(x, 200);
    draw();

    // All chapters, below the name of this one. A click next to them only closes the list.
    click_shown(120, 35);
    CHECK(ui_menu_is_open());
    click_at(WIDTH - 100, y);
    settle();
    CHECK(!ui_menu_is_open() && book->reading == 0 && color_at(x, y, PINK));
    click_shown(120, 35);
    press(KEY_RIGHT); // not for the pages
    press(KEY_DOWN);
    press(KEY_DOWN);
    press(KEY_DOWN);
    press(KEY_ENTER);
    settle();
    CHECK(!ui_menu_is_open() && book->reading == 3 && color_at(x, y, RED));
    press(KEY_L);
    settle();
    CHECK(ui_menu_is_open());
    press(KEY_END);
    press(KEY_ENTER);
    settle();
    CHECK(book->reading == 29);
    press(KEY_L);
    press(KEY_BACK); // closes the list, not the chapter
    settle();
    CHECK(!ui_menu_is_open() && book->reading == 29);
    click_shown(onward, bottom);
    CHECK(book->reading == 29);

    // A finger on the knob moves it, and does not swipe.
    press(KEY_HOME);
    settle();
    touch_down(send_event, 1, x, y, 1); // shows it
    touch_up(send_event, 1);
    draw();
    draw();
    drag_finger(208, bottom, fourth - 208, -100, true);
    settle();
    CHECK(book->reading == 29 && color_at(x, y, YELLOW));
    app_stop();
}

static void test_pinching(const char *root)
{
    const int x = WIDTH / 2, y = HEIGHT / 2;
    char books[100];
    snprintf(books, sizeof books, "%s/pinching", root);
    write_picture(inside(books, "One/Chapter 1"), "1.bmp", RED);
    write_picture(inside(books, "One/Chapter 1"), "2.bmp", GREEN);
    write_picture(inside(books, "One/Chapter 1"), "3.bmp", BLUE);
    app_start(books);
    settle();
    open_manga("One");
    press(KEY_HOME);
    press(KEY_ENTER);
    press(KEY_3);
    press(KEY_HOME);
    settle();

    // On a touchpad. The end of the first page stays under the pointer, however many events
    // there are for one frame.
    drag_finger(x, 690, 0, -600, true);
    drag_finger(x, 690, 0, -600, true);
    settle();
    Quad before = page_quad(1);
    CHECK(before.y > 50 && before.y < 650);
    for (int i = 0; i < 4; i++)
        app_event(&(Event){.type = EVENT_ZOOM, .x = x, .y = before.y, .zoom = 1.1f});
    settle();
    Quad after = page_quad(1);
    CHECK(about(after.y, before.y) && about(after.w, before.w * 1.4641f));
    app_event(&(Event){.type = EVENT_ZOOM, .x = x, .y = before.y, .zoom = 1 / 1.4641f});
    settle();
    after = page_quad(1);
    CHECK(about(after.y, before.y) && about(after.w, before.w));
    // The wheel does the same.
    point_at(x, before.y);
    for (int i = 0; i < 3; i++)
        scroll(-120, false, true);
    settle();
    after = page_quad(1);
    CHECK(about(after.y, before.y) && about(after.w, before.w * 1.728f));
    press(KEY_ZOOM_RESET);
    settle();

    // On a touch screen. What was between the fingers stays there, also when they move.
    press(KEY_HOME);
    settle();
    drag_finger(x, 690, 0, -600, true);
    drag_finger(x, 690, 0, -600, true);
    settle();
    before = page_quad(1);
    pass_time(1000000000);
    touch_down(send_event, 1, x - 100, before.y, 1);
    touch_down(send_event, 2, x + 100, before.y, 1);
    touch_down(send_event, 3, 5, 5, 1); // does not count
    for (int i = 1; i <= 10; i++) {
        touch_move(send_event, 1, x - 100 - 5 * (float)i, before.y - 4 * (float)i);
        touch_move(send_event, 3, 5 * (float)i, 5);
        touch_move(send_event, 2, x + 100 + 5 * (float)i, before.y - 4 * (float)i);
        if (i % 3 == 0)
            draw();
    }
    settle();
    after = page_quad(1);
    CHECK(about(after.y, before.y - 40) && about(after.w, before.w * 1.5f));
    // One is lifted, and the other scrolls on, from where it is and without a jump.
    touch_up(send_event, 1);
    touch_up(send_event, 3);
    settle();
    CHECK(about(page_quad(1).y, after.y));
    touch_move(send_event, 2, x + 150, before.y - 60);
    touch_move(send_event, 2, x + 150, before.y - 90);
    settle();
    CHECK(about(page_quad(1).y, after.y - 30));
    pass_time(200000000);
    touch_up(send_event, 2);
    settle();
    CHECK(about(page_quad(1).y, after.y - 30));

    // Neither turns the page, nor is it a tap.
    press(KEY_1);
    press(KEY_HOME);
    settle();
    CHECK(color_at(x, y, RED));
    pass_time(1000000000);
    touch_down(send_event, 1, x + 200, y, 1);
    touch_down(send_event, 2, x + 300, y, 1);
    touch_up(send_event, 2);
    touch_up(send_event, 1);
    settle();
    CHECK(color_at(x, y, RED));
    touch_down(send_event, 1, x + 200, y, 1);
    touch_down(send_event, 2, x + 300, y, 1);
    touch_move(send_event, 2, x + 250, y); // no smaller than the window
    touch_up(send_event, 1);
    for (int i = 0; i < 20; i++) {
        touch_move(send_event, 2, x + 250 - 20 * (float)i, y);
        draw();
    }
    touch_up(send_event, 2);
    settle();
    CHECK(color_at(x, y, RED) && page_top() == 0 && about(page_quad(0).h, HEIGHT));
    drag_finger(600, y, -300, 0, true); // but the next finger does
    settle();
    CHECK(color_at(x, y, GREEN));
    // There are limits, even if both fingers are in the same place.
    touch_down(send_event, 1, x, y, 1);
    touch_down(send_event, 2, x, y, 1);
    touch_move(send_event, 2, x + 400, y);
    touch_cancel(send_event);
    settle();
    CHECK(about(page_quad(0).h, HEIGHT * 8.0f) && color_at(x, y, GREEN));
    touch_move(send_event, 2, x, y); // the system has it now
    settle();
    CHECK(about(page_quad(0).h, HEIGHT * 8.0f));
    press(KEY_BACK);
    press(KEY_BACK);
    settle();

    // Other screens cannot be zoomed, and an open menu keeps it to itself.
    press(KEY_L);
    settle();
    app_event(&(Event){.type = EVENT_ZOOM, .x = x, .y = y, .zoom = 2});
    settle();
    CHECK(ui_menu_is_open());
    press(KEY_BACK);
    app_stop();
}

static void test_covers(const char *root)
{
    char books[100];
    snprintf(books, sizeof books, "%s/covers", root);
    write_picture(inside(books, "One/Chapter 2"), "1.bmp", RED);
    app_start(books);
    settle();
    const uint32_t *cover = library_find("One")->cover.pixels;
    CHECK(cover && on_screen(RED));

    // More chapters after the first one change nothing but their number.
    write_picture(inside(books, "One/Chapter 3"), "1.bmp", GREEN);
    Manga *manga = reload("One", RED);
    CHECK(manga->chapters == 2 && manga->cover.pixels == cover && manga->fade == 1);
    open_manga("One");
    write_picture(inside(books, "One/Chapter 4"), "1.bmp", GREEN);
    manga = reload("One", RED);
    CHECK(manga->chapters == 3 && manga->cover.pixels == cover);
    press(KEY_BACK);
    settle();

    // An earlier one has another first page, and a real cover comes before any page.
    write_picture(inside(books, "One/Chapter 1"), "1.bmp", GREEN);
    CHECK(reload("One", RED)->chapters == 4 && on_screen(GREEN) && !on_screen(RED));
    write_picture(inside(books, "One"), "cover.bmp", BLUE);
    reload("One", GREEN);
    CHECK(on_screen(BLUE) && !on_screen(GREEN));
    // The same name, but not the same file.
    write_page(inside(books, "One"), "cover.bmp", 50, 75, RED, 75, RED);
    reload("One", BLUE);
    CHECK(on_screen(RED) && !on_screen(BLUE));
    CHECK(fs_write(inside(books, "One/cover.bmp"), "broken", 6));
    CHECK(!reload("One", RED)->cover.width && !on_screen(RED));
    app_stop();
}

typedef struct {
    const char *name;
    uint32_t color; // of the picture, 0: it is not one
    bool packed;
} Zipped;

// As if the GPU had taken all pictures of the last frame. Returns how many it has.
static int take_pictures(void)
{
    int count = 0;
    for (int i = 0; i < list.count; i++) {
        Image *image = list.quads[i].kind == QUAD_IMAGE ? list.quads[i].image : NULL;
        if (!image)
            continue;
        if (!image->texture)
            image->texture = (uint32_t)i + 1;
        free(image->pixels);
        image->pixels = NULL;
        count++;
    }
    return count;
}

static void lose_pictures(void)
{
    app_pictures_lost();
    while (image_next_dead_texture()) {}
    for (int i = 0; i < library_update()->count; i++)
        CHECK(!library_update()->manga[i].cover.texture);
    settle();
    for (int i = 0; i < list.count; i++)
        CHECK(list.quads[i].kind != QUAD_IMAGE || list.quads[i].image->pixels);
}

// The driver of the GPU has crashed, and the pictures that it had are gone.
static void test_lost_pictures(const char *root)
{
    char books[100];
    snprintf(books, sizeof books, "%s/lost", root);
    write_picture(inside(books, "One/Chapter 1"), "1.bmp", RED);
    write_picture(inside(books, "One/Chapter 1"), "2.bmp", GREEN);
    write_picture(inside(books, "One/Chapter 1"), "3.bmp", BLUE);
    write_picture(inside(books, "Two/Chapter 1"), "1.bmp", BLUE);
    app_start(books);
    settle();
    CHECK(on_screen(RED) && on_screen(BLUE) && take_pictures() == 2);
    settle();
    CHECK(!on_screen(RED) && !on_screen(BLUE)); // only the GPU could draw them
    lose_pictures();
    CHECK(on_screen(RED) && on_screen(BLUE));

    // While a cover is loaded again, and would stay as it is if nothing has changed.
    CHECK(take_pictures() == 2);
    library_reload("One");
    draw();
    lose_pictures();
    CHECK(on_screen(RED) && on_screen(BLUE));

    // The cover, and the light behind it, which is a picture too.
    open_manga("One");
    static uint32_t before[WIDTH * HEIGHT];
    memcpy(before, pixels, sizeof before);
    CHECK(take_pictures() == 2);
    lose_pictures();
    CHECK(memcmp(before, pixels, sizeof before) == 0);

    // The reader stays at the same page, in each view.
    for (int view = KEY_1; view <= KEY_3; view++) {
        app_show_chapter(0);
        settle();
        press((Key)view);
        press(KEY_RIGHT);
        settle();
        memcpy(before, pixels, sizeof before);
        CHECK(take_pictures() > 0);
        lose_pictures();
        CHECK(memcmp(before, pixels, sizeof before) == 0);
        press(KEY_1);
        press(KEY_HOME);
        press(KEY_BACK);
        settle();
    }
    app_stop();
}

static void put(unsigned char **to, uint32_t value, int bytes)
{
    for (int i = 0; i < bytes; i++)
        *(*to)++ = (unsigned char)(i < 4 ? value >> 8 * i : 0);
}

static void write_zip(const char *path, const Zipped *files, int count)
{
    static unsigned char file[1 << 20], directory[1 << 16];
    unsigned char *out = file, *entry = directory;
    char folder[200];
    snprintf(folder, sizeof folder, "%.199s", path);
    *strrchr(folder, '/') = 0;
    for (int i = 0; i < count; i++) {
        char *picture = fs_join(folder, "to be zipped.bmp");
        size_t size = 5;
        unsigned char *data = NULL;
        if (files[i].color) {
            write_picture(folder, "to be zipped.bmp", files[i].color);
            data = fs_read(picture, 65535, &size);
            CHECK(data);
            remove(picture);
        }
        free(picture);
        uint32_t length = (uint32_t)strlen(files[i].name), offset = (uint32_t)(out - file);
        uint32_t packed = (uint32_t)size + (files[i].packed ? 5 : 0);
        CHECK((size_t)(out - file) + packed + 400 < sizeof file);
        // The same in both places, apart from where they start.
        for (int k = 0; k < 2; k++) {
            unsigned char **to = k ? &entry : &out;
            put(to, k ? 0x02014b50 : 0x04034b50, 4);
            put(to, 20, k ? 4 : 2); // version
            put(to, 0, 2);
            put(to, files[i].packed ? 8 : 0, 2);
            put(to, 0, 8); // time, checksum
            put(to, packed, 4);
            put(to, (uint32_t)size, 4);
            put(to, length, 2);
            put(to, k ? 0 : 3, 2); // extra field, which only one of them has
            put(to, 0, k ? 10 : 0);
            if (k)
                put(to, offset, 4);
            memcpy(*to, files[i].name, length);
            *to += length;
            put(to, 0, k ? 0 : 3);
        }
        if (files[i].packed) { // as one block that is not made any smaller
            put(&out, 1, 1);
            put(&out, (uint32_t)size, 2);
            put(&out, ~(uint32_t)size, 2);
        }
        memcpy(out, data ? data : (const unsigned char *)"notes", size);
        out += size;
        free(data);
    }
    uint32_t length = (uint32_t)(entry - directory), offset = (uint32_t)(out - file);
    memcpy(out, directory, length);
    out += length;
    put(&out, 0x06054b50, 4);
    put(&out, 0, 4);
    put(&out, (uint32_t)count, 2);
    put(&out, (uint32_t)count, 2);
    put(&out, length, 4);
    put(&out, offset, 4);
    put(&out, 7, 2);
    memcpy(out, "comment", 7);
    out += 7;
    CHECK(fs_write(path, file, (size_t)(out - file)));
}

// Whatever is in a file, reading it must not do any harm.
static void test_broken_zips(const char *folder)
{
    static const Zipped files[] = {{"1.bmp", RED, true}, {"2.bmp", GREEN, false}};
    char *good = fs_join(folder, "good.zip"), *bad = fs_join(folder, "bad.zip");
    fs_make_dirs(folder);
    size_t size, page;
    write_zip(good, files, 2);
    unsigned char *data = fs_read(good, 1 << 20, &size), *copy = malloc(size);
    CHECK(data && copy);
    uint32_t random = 1;
    for (int i = 0; i < 400; i++) {
        memcpy(copy, data, size);
        size_t length = size;
        if (i < 100) // cut off
            length = i < 60 ? size - (size_t)i : (size_t)(i - 59);
        for (int k = 0; i >= 100 && k < 1 + i % 3; k++) {
            random = random * 1664525 + 1013904223;
            // Mostly near the end, where the directory is.
            size_t at = (random >> 8) % (i % 4 ? 180 : size);
            copy[size - 1 - at] = (unsigned char)(i % 2 ? 255 : random >> 4);
        }
        CHECK(fs_write(bad, copy, length));
        FsList names;
        if (zip_list(bad, &names)) {
            for (int k = 0; k < names.count; k++)
                free(zip_read(bad, names.entries[k].name, 1 << 20, &page));
            fs_list_free(&names);
        }
        free(zip_read(bad, "1.bmp", 1 << 20, &page));
    }
    unsigned char *whole = zip_read(good, "2.bmp", 1 << 20, &page);
    CHECK(whole && page > 54 && memcmp(whole, "BM", 2) == 0);
    free(whole);
    CHECK(!zip_read(good, "2.bmp", page - 1, &page) && !zip_read(good, "3.bmp", 1 << 20, &page));
    free(copy);
    free(data);
    free(good);
    free(bad);
}

// Chapters in ZIP files work like those in folders.
static void test_archives(const char *root)
{
    char books[100];
    snprintf(books, sizeof books, "%s/archives", root);
    test_broken_zips(inside(root, "zips"));
    static const Zipped first[] = {
        {"__MACOSX/pages/._1.bmp", PINK, false}, {"notes.txt", 0, false}, {"pages/", 0, false},
        {"pages/.0.bmp", PINK, false}, {"pages/10.bmp", BLUE, false},
        {"pages/2.bmp", GREEN, true}, {"/pages/1.bmp", RED, true}};
    static const Zipped one[] = {{"1.bmp", YELLOW, true}};
    fs_make_dirs(inside(books, "One"));
    fs_make_dirs(inside(books, "Bad"));
    write_zip(inside(books, "One/Chapter 1.cbz"), first, 7);
    write_zip(inside(books, "One/Chapter 1.5.CBR"), one, 1); // the wrong name for a ZIP file
    write_picture(inside(books, "One/Chapter 2"), "1.bmp", PINK);
    write_zip(inside(books, "One/One v03 (2019).zip"), one, 1);
    CHECK(fs_write(inside(books, "Bad/Chapter 1.cbr"), "Rar!\x1A\x07 and so on, for a while", 30));
    app_start(books);
    settle();
    CHECK(library_find("One")->chapters == 4 && library_find("Bad")->chapters == 1);
    CHECK(library_find("One")->cover.width && !library_find("Bad")->cover.width);
    CHECK(on_screen(RED) && !on_screen(PINK));

    open_manga("One");
    Book *book = book_update();
    CHECK(book->chapter_count == 4);
    static const struct {
        const char *name, *title;
        double number;
        int pages;
    } chapters[] = {{"Chapter 1.cbz", "Chapter 1", 1, 3}, {"Chapter 1.5.CBR", "Chapter 1.5", 1.5, 1},
                    {"Chapter 2", "Chapter 2", 2, 1}, {"One v03 (2019).zip", "One v03 (2019)", -1, 1}};
    for (int i = 0; i < 4; i++) {
        CHECK(strcmp(book->chapters[i].name, chapters[i].name) == 0);
        CHECK(strcmp(book->chapters[i].title, chapters[i].title) == 0);
        CHECK(book->chapters[i].number == chapters[i].number);
        CHECK(book->chapters[i].pages == chapters[i].pages);
    }

    press(KEY_HOME);
    press(KEY_ENTER);
    press(KEY_1);
    static const uint32_t colors[] = {RED, GREEN, BLUE};
    settle();
    CHECK(book->page_count == 3);
    press(KEY_HOME);
    for (int i = 0; i < 3; i++) {
        settle();
        CHECK(color_at(WIDTH / 2, HEIGHT / 2, colors[i]));
        press(KEY_PAGE_DOWN);
    }
    settle(); // on to the next file
    CHECK(book->reading == 1 && color_at(WIDTH / 2, HEIGHT / 2, YELLOW));
    press(KEY_BACK);
    settle();
    CHECK(book->chapters[0].progress.read);
    press(KEY_BACK);

    // Another first page in the same file.
    write_zip(inside(books, "One/Chapter 1.cbz"), first + 4, 1);
    reload("One", RED);
    CHECK(on_screen(BLUE) && !on_screen(RED));

    open_manga("One");
    CHECK(book->chapters[0].progress.read && book->chapters[0].pages == 1);
    app_remove("One", "Chapter 1.cbz");
    WAIT_FOR(!exists(books, "One/Chapter 1.cbz") && book->chapter_count == 3)
    settle();
    CHECK(book->chapter_count == 3 && library_find("One")->chapters == 3);
    press(KEY_BACK);
    settle();
    CHECK(on_screen(YELLOW));

    open_manga("Bad");
    CHECK(book->chapter_count == 1 && book->chapters[0].pages == 0);
    press(KEY_HOME);
    press(KEY_ENTER);
    settle();
    CHECK(book->pages_listed && book->page_count == 0);
    app_stop();
}

// Looks for this in the library and opens the first that is found.
static void open_found(const char *words, const char *expected)
{
    press(KEY_F);
    press(KEY_BACKSPACE);
    type(words);
    settle();
    press(KEY_DOWN);
    press(KEY_ENTER);
    settle();
    const Book *book = book_update();
    CHECK(book->title && strcmp(book->title, expected) == 0);
    press(KEY_BACK);
    press(KEY_BACK);
    settle();
    CHECK(!book->title && !typing);
}

// The same manga has another name on a website, and other manga have the same.
static void test_titles(const char *root)
{
    char books[100];
    snprintf(books, sizeof books, "%s/titles", root);
    write_picture(inside(books, "Attack on Titan/Chapter 1"), "1.bmp", RED);
    write_picture(inside(books, "volumes/Chapter 1"), "1.bmp", GREEN);
    write_picture(inside(books, "NEW - Adventure/Chapter 1"), "1.bmp", BLUE);
    WEB(web.down = web.slow = web.more = false);
    app_start(books);
    settle();
    const Library *library = library_update();
    Book *book = book_update();

    // The question does not disturb anybody who is reading, and may stay without an answer.
    app_add(LINK(4), false);
    app_show_manga("Attack on Titan");
    settle();
    app_show_chapter(0);
    WAIT_FOR(!download_is_asking(LINK(4)))
    settle();
    CHECK(book->reading == 0 && !ui_is_asking() && app_is_adding(LINK(4)));
    press(KEY_BACK);
    WAIT_FOR(ui_is_asking())
    press(KEY_ENTER); // nothing is selected
    settle();
    CHECK(ui_is_asking() && book->title);
    press(KEY_BACK);
    settle();
    CHECK(!ui_is_asking() && !app_is_adding(LINK(4)) && book->stored.source_count == 0);
    press(KEY_BACK);
    settle();
    CHECK(!book->title && library->count == 3 && !exists(books, "Shingeki no Kyojin"));

    // It is the same.
    paste(LINK(4));
    WAIT_FOR(ui_is_asking())
    press(KEY_DOWN);
    press(KEY_ENTER);
    WAIT_FOR(book->title && book->stored.source_count == 1)
    settle();
    CHECK(strcmp(book->title, "Attack on Titan") == 0 && !exists(books, "Shingeki no Kyojin"));
    CHECK(book->chapters[0].path && book->chapters[0].offer_count == 1 && library->count == 3);
    CHECK(ask("SELECT count(*) FROM title WHERE language IN ('en', 'ja') AND source ="
              " (SELECT max(id) FROM source)") == 3);
    press(KEY_BACK);
    settle();
    open_found("shin kyo", "Attack on Titan");
    open_found("\xE6\x92\x83", "Attack on Titan");
    open_found("titan", "Attack on Titan");
    paste(LINK(4)); // now that is known
    WAIT_FOR(book->title)
    CHECK(strcmp(book->title, "Attack on Titan") == 0);
    press(KEY_BACK);
    settle();

    // The site has another one with the same title, so that must be something else.
    paste(LINK(5));
    WAIT_FOR(book->title)
    settle();
    CHECK(strcmp(book->title, "Shingeki no Kyojin") == 0 && library->count == 4);
    CHECK(book->stored.source_count == 1);
    press(KEY_BACK);
    settle();

    // Only the title is the same. With the pointer; what is behind the question gets nothing.
    paste(LINK(2));
    WAIT_FOR(ui_is_asking())
    pass_time(400000000);
    click_at(100, 200); // a cover
    settle();
    CHECK(ui_is_asking() && !book->title);
    click_at(WIDTH / 2, 240 + 84 + 38 + 19);
    WAIT_FOR(book->title)
    settle();
    CHECK(strcmp(book->title, "Volumes (2)") == 0 && book->chapter_count == 3);
    press(KEY_BACK);
    settle();
    CHECK(library->count == 5 && library_find("volumes")->chapters == 1);

    // Two at once, asked about one after the other.
    write_picture(inside(books, "bad title/Chapter 1"), "1.bmp", RED);
    write_picture(inside(books, ".. bad.title/Chapter 1"), "1.bmp", RED);
    press(KEY_F5);
    settle();
    app_add(LINK(1), false);
    app_add(LINK(3), false);
    for (int i = 0; i < 2; i++) {
        WAIT_FOR(ui_is_asking())
        press(KEY_DOWN);
        press(KEY_ENTER);
        draw();
    }
    WAIT_FOR(!app_is_adding(LINK(1)) && !app_is_adding(LINK(3)))
    settle();
    CHECK(!exists(books, "New Adventure") && !exists(books, "_._.._bad_title"));
    CHECK(library->count == 6);
    if (book->title)
        press(KEY_BACK);
    settle();
    open_found("adventure", "NEW - Adventure");

    // Deleted, it comes back to where its progress is.
    open_manga("Attack on Titan");
    book_mark(0, true);
    press(KEY_BACK);
    app_remove("Attack on Titan", NULL);
    app_add(LINK(4), false);
    WAIT_FOR(book->title && book->listed && book->chapter_count)
    settle();
    CHECK(strcmp(book->title, "Attack on Titan") == 0 && book->chapters[0].progress.read);
    CHECK(!book->chapters[0].path && book->chapters[0].offer);
    press(KEY_BACK);
    settle();

    // Two of the site with the same title at the same moment, and neither is known.
    app_remove("Attack on Titan", NULL);
    WAIT_FOR(!library_find("Attack on Titan"))
    app_remove("Shingeki no Kyojin", NULL);
    WAIT_FOR(!library_find("Shingeki no Kyojin"))
    app_remove("Volumes (2)", NULL);
    WAIT_FOR(!library_find("Volumes (2)"))
    ask("DELETE FROM source WHERE url LIKE '%0000002-%' OR url LIKE '%0000004-%'"
        " OR url LIKE '%0000005-%'");
    app_stop();
    app_start(books);
    settle();
    app_add(LINK(2), false); // the others wait for the answer about this one
    WAIT_FOR(ui_is_asking())
    app_add(LINK(4), false);
    WAIT_FOR(!download_is_asking(LINK(4)))
    app_add(LINK(5), false);
    WAIT_FOR(!download_is_asking(LINK(5)))
    settle();
    press(KEY_BACK);
    WAIT_FOR(!app_is_adding(LINK(4)) && !app_is_adding(LINK(5)))
    settle();
    CHECK(library_find("Shingeki no Kyojin") && library_find("Shingeki no Kyojin (2)"));
    if (book->title)
        press(KEY_BACK);
    settle();

    // Nor does one get the folder, and with it the progress, that another one had.
    ask("DELETE FROM source WHERE url LIKE '%0000005-%'");
    app_remove("Shingeki no Kyojin", NULL);
    WAIT_FOR(!library_find("Shingeki no Kyojin"))
    app_remove("Shingeki no Kyojin (2)", NULL);
    WAIT_FOR(!library_find("Shingeki no Kyojin (2)"))
    app_add(LINK(5), false);
    WAIT_FOR(book->title)
    settle();
    CHECK(strcmp(book->title, "Shingeki no Kyojin (2)") == 0);
    press(KEY_BACK);
    settle();

    // The program ends before there is an answer.
    paste(LINK(2));
    WAIT_FOR(ui_is_asking())
    app_stop();
    CHECK(!ui_is_asking() && !exists(books, "Volumes (2)"));
}

// The site does not have what the user thought it has, or the user prefers another title.
static void test_chosen_titles(const char *root)
{
    char books[100];
    snprintf(books, sizeof books, "%s/chosen", root);
    write_picture(inside(books, "Attack on Titan/Chapter 1"), "1.bmp", RED);
    write_picture(inside(books, "Bee"), "1.bmp", YELLOW);
    write_picture(inside(books, "Zed/Chapter 1"), "1.bmp", BLUE);
    WEB(web.down = web.slow = web.more = false);
    static const char dangling[] = "SELECT count(*) FROM pragma_foreign_key_check";
    int before = ask(dangling); // the tests before this one have cut some corners
    app_start(books);
    settle();
    const Library *library = library_update();
    Book *book = book_update();
    open_manga("Attack on Titan");
    press(KEY_T); // it has no other titles
    draw();
    CHECK(!ui_menu_is_open());
    book_mark(0, true);
    press(KEY_BACK);
    settle();
    press(KEY_HOME);
    press(KEY_RIGHT);
    settle();
    paste(LINK(4));
    WAIT_FOR(ui_is_asking())
    press(KEY_DOWN);
    press(KEY_ENTER);
    WAIT_FOR(book->title && book->stored.source_count == 1)
    settle();
    CHECK(strcmp(book->stored.sources[0].title, "Shingeki no Kyojin") == 0);

    // Only what is shown changes, and with it the order of the library.
    pick(KEY_T, KEY_DOWN, 1);
    CHECK(strcmp(book->title, "Attack on Titan") == 0 && exists(books, "Attack on Titan"));
    WAIT_FOR(strcmp(library_name("Attack on Titan"), "Shingeki no Kyojin") == 0)
    CHECK(book->chapters[0].progress.read);
    press(KEY_BACK);
    settle();
    CHECK(strcmp(library->manga[0].title, "Bee") == 0);
    CHECK(strcmp(library->manga[1].title, "Attack on Titan") == 0);
    CHECK(strcmp(manga_name(&library->manga[1]), "Shingeki no Kyojin") == 0);
    CHECK(on_screen(RED) && on_screen(YELLOW) && on_screen(BLUE));
    for (int i = 0; i < 3; i++)
        CHECK(library->manga[i].cover.pixels &&
              near_color(library->manga[i].cover.pixels[COVER_W * COVER_H / 2],
                         i == 0 ? YELLOW : i == 1 ? RED : BLUE));
    press(KEY_ENTER); // still selected, in its new place
    settle();
    CHECK(book->title && strcmp(book->title, "Attack on Titan") == 0);
    press(KEY_BACK);
    settle();

    // Known by all of its names, and by which tells whether that has to be explained.
    open_found("titan", "Attack on Titan");
    open_found("shin kyo", "Attack on Titan");
    NameMatch match;
    names_update();
    CHECK(names_search("titan", &match, 1) == 1 && strcmp(match.other, "Attack on Titan") == 0);
    CHECK(names_search("shingeki", &match, 1) == 1 && !match.other);

    // The order changes while covers are on their way to where they were asked for. One has
    // got another cover, from the site.
    for (int i = 0; i < 3; i++)
        library_reload(library->manga[i].title);
    draw();
    StoredNames chosen = {.titles = malloc(sizeof *chosen.titles), .title_count = 1};
    CHECK(chosen.titles && library->manga[2].state == MANGA_LOADING);
    chosen.titles[0] = (StoredTitle){"Zed", "A last one"};
    library_set_names(chosen);
    settle();
    CHECK(strcmp(library->manga[0].title, "Zed") == 0);
    for (int i = 0; i < 3; i++)
        CHECK(library->manga[i].cover.pixels &&
              near_color(library->manga[i].cover.pixels[COVER_W * COVER_H / 2],
                         i == 0 ? BLUE : i == 1 ? GREEN : YELLOW));

    // Remembered, also when the list is made anew.
    app_stop();
    app_start(books);
    WAIT_FOR(library->count == 3 && strcmp(library->manga[1].title, "Attack on Titan") == 0)
    settle();
    press(KEY_F5);
    settle();
    CHECK(library->count == 3 && strcmp(library->manga[1].title, "Attack on Titan") == 0);

    // Pages without a folder of their own are called like the manga.
    static const SiteTitle titles[] = {{"Wasp", "en"}, {"Bee", "en"}};
    const SiteManga wasp = {"Site A", "https://a.example/w", NULL, 0, NULL, 0, titles, 2, NULL, {0}};
    store_sync("Bee", &wasp, true); // it is not known, so nothing happens
    open_manga("Bee");
    CHECK(book->stored.source_count == 0);
    store_sync("Bee", &wasp, false);
    press(KEY_F5);
    settle();
    CHECK(book->stored.source_count == 1 && book->stored.title_count == 2);
    // With the pointer: the line below the title, then the second entry.
    click_at(320, 76 + 48);
    draw();
    CHECK(ui_menu_is_open());
    click_at(320, 76 + 61 + 4 + 6 + 34 + 17);
    settle();
    WAIT_FOR(strcmp(library_name("Bee"), "Wasp") == 0 && chapter_called("Wasp"))
    // The first entry is the folder.
    pick(KEY_T, KEY_HOME, 1);
    WAIT_FOR(strcmp(library_name("Bee"), "Bee") == 0 && chapter_called("Bee"))
    CHECK(ask("SELECT count(*) FROM manga WHERE title IS NOT NULL") == 1);
    press(KEY_BACK);
    settle();

    // It was something else after all: the source goes, and its download stops. Another one
    // stays, and so does what is on disk.
    open_manga("Attack on Titan");
    static const SiteChapter chapters[] = {{"b/1", "", "", "en", 1, -1}, {"b/7", "", "", "en", 7, -1}};
    static const SiteTitle others[] = {{"Titans", "en"}};
    store_sync("Attack on Titan",
               &(SiteManga){"Site B", "https://b.example/t", NULL, 0, chapters, 2, others, 1, NULL, {0}}, false);
    press(KEY_F5);
    WAIT_FOR(book->stored.source_count == 2)
    WAIT_FOR(!download_is_asking(LINK(4)))
    settle();
    Chapter *second = &book->chapters[1];
    CHECK(second->offer && strcmp(site_of(second), "MangaDex") == 0);
    char name[100];
    snprintf(name, sizeof name, "%s", second->name);
    book_choose(1, second->offers[0]);
    WEB(web.slow = true);
    press(KEY_HOME);
    press(KEY_DOWN);
    press(KEY_D);
    WAIT_FOR(download_info("Attack on Titan", name).total == 3)
    WAIT_FOR(ask("SELECT count(*) FROM download") == 1)
    app_refresh(); // the answer must not bring it back
    pick(KEY_T, KEY_HOME, 0); // nothing changes: the menu starts at what is chosen
    pick(KEY_T, KEY_DOWN, 1);
    WAIT_FOR(strcmp(library_name("Attack on Titan"), "Shingeki no Kyojin") != 0)
    pick(KEY_T, KEY_HOME, 1);
    pick(KEY_T, KEY_DOWN, 1);
    WAIT_FOR(strcmp(library_name("Attack on Titan"), "Shingeki no Kyojin") == 0)
    app_refresh();
    press(KEY_S);
    draw();
    press(KEY_END);
    press(KEY_ENTER);
    draw();
    CHECK(ui_menu_is_open() && book->stored.source_count == 2); // which one?
    press(KEY_END);
    press(KEY_ENTER);
    settle();
    CHECK(!ui_menu_is_open() && book->stored.source_count == 2);
    press(KEY_S);
    draw();
    press(KEY_END);
    press(KEY_ENTER);
    draw();
    app_refresh();
    press(KEY_HOME);
    press(KEY_ENTER);
    draw();
    CHECK(download_info("Attack on Titan", name).state == DOWNLOAD_NONE);
    WEB(web.slow = false);
    WAIT_FOR(!download_is_asking(LINK(4)) && book->stored.source_count == 1)
    press(KEY_F5);
    settle();
    CHECK(book->stored.source_count == 1 && strcmp(book->stored.sources[0].site, "Site B") == 0);
    CHECK(book->stored.title_count == 1 && book->stored.tag_count == 0);
    CHECK(book->chapter_count == 2 && book->chapters[0].path && book->chapters[0].progress.read);
    WAIT_FOR(strcmp(library_name("Attack on Titan"), "Attack on Titan") == 0)
    CHECK(!exists(inside(books, "Attack on Titan"), name));
    CHECK(ask("SELECT count(*) FROM download") == 0);
    CHECK(ask(dangling) == before);

    // What another source has too, stays the title.
    pick(KEY_T, KEY_DOWN, 1);
    WAIT_FOR(strcmp(library_name("Attack on Titan"), "Titans") == 0)
    store_sync("Attack on Titan",
               &(SiteManga){"Site C", "https://c.example/t", NULL, 0, NULL, 0, others, 1, NULL, {0}}, false);
    press(KEY_F5);
    settle();
    CHECK(book->stored.source_count == 2 && book->stored.title_count == 1);
    app_remove_source(0);
    WAIT_FOR(book->stored.source_count == 1)
    settle();
    CHECK(strcmp(library_name("Attack on Titan"), "Titans") == 0);
    app_remove_source(0);
    WAIT_FOR(book->stored.source_count == 0)
    settle();
    CHECK(book->chapter_count == 1);
    WAIT_FOR(strcmp(library_name("Attack on Titan"), "Attack on Titan") == 0)
    // What came from there meanwhile is ours, but not from anywhere.
    store_downloaded("Attack on Titan", "Late", 1000000);
    WAIT_FOR(ask("SELECT count(*) FROM chapter WHERE name = 'Late' AND origin IS NULL") == 1)
    press(KEY_BACK);
    settle();

    // The site is asked about once more, and this time the answer is no.
    paste(LINK(4));
    WAIT_FOR(ui_is_asking())
    press(KEY_DOWN);
    press(KEY_DOWN);
    press(KEY_ENTER);
    WAIT_FOR(book->title && book->stored.source_count == 1)
    settle();
    CHECK(strcmp(book->title, "Shingeki no Kyojin") == 0 && library->count == 4);
    app_stop();
}

static void set_updates(bool by_itself, bool fetch)
{
    Settings settings = *settings_get();
    settings.no_updates = !by_itself;
    settings.fetch_new = fetch;
    settings_set(settings);
}

// As if the site had it only from now on.
static void forget_new_chapter(void)
{
    ask("DELETE FROM offer WHERE number = 6");
    ask("UPDATE source SET mark = 'first'");
}

// Asks the site, which has it, and waits until the app would tell about it.
static void check_for_new_chapter(void)
{
    press(KEY_F5);
    WAIT_FOR(ask("SELECT count(*) FROM offer WHERE number = 6") == 1)
    for (int i = 0; i < 200; i++) {
        draw();
        SLEEP_MS(1);
    }
    settle();
}

static void click_panel(float right, float up) // counted from its bottom left corner
{
    Quad panel = news_panel(&list);
    CHECK(panel.w > 0);
    click_at(panel.x + right - (float)side(), panel.y + panel.h - up);
}

static void test_updates(const char *root)
{
    const uint64_t minute = 60000000000u, half_day = 12 * 60 * minute;
    char books[100];
    snprintf(books, sizeof books, "%s/updates", root);
    write_picture(inside(books, "One/Chapter 1"), "1.bmp", RED);
    WEB(web.more = false);
    app_start(books);
    settle();
    paste(LINK(1));
    WAIT_FOR(book_update()->title && book_update()->listed && book_update()->chapter_count > 1)
    app_stop();
    // Sites that nobody knows, and manga that the site does not know or that are gone.
    ask("INSERT INTO source(manga, site, url, synced) SELECT id, 'Nobody', 'x', 0 FROM manga"
        " WHERE name = 'New Adventure'");
    ask("INSERT INTO source(manga, site, url, synced) SELECT id, 'MangaDex', '" LINK(9) "', 0"
        " FROM manga WHERE name = 'New Adventure'");
    ask("INSERT INTO manga(library, name) SELECT library, 'Gone' FROM manga"
        " WHERE name = 'New Adventure' LIMIT 1");
    ask("INSERT INTO source(manga, site, url, synced) SELECT id, 'MangaDex', '" LINK(3) "', 0"
        " FROM manga WHERE name = 'Gone'");

    // Asks once when the app is opened, about all manga at once. Nothing has changed.
    set_updates(true, false);
    WEB(web.marks = web.look_ups = 0);
    app_start(books);
    WAIT_FOR(counted(&web.marks) == 1)
    settle();
    CHECK(counted(&web.look_ups) == 0 && !news_waiting() && notices == 0);
    CHECK(redraw_at > plat_now_ns() + 14 * minute); // no frames are drawn until then

    // Half a day later there is a new chapter. The window is hidden, so nothing is drawn.
    WEB(web.more = true);
    pass_time(half_day - 2 * minute);
    app_work();
    settle();
    CHECK(counted(&web.marks) == 1);
    pass_time(2 * minute);
    for (int i = 0; !notices; i++) {
        CHECK(i < 10000);
        pass_time(16000000);
        app_work();
        SLEEP_MS(1);
    }
    CHECK(strcmp(last_notice, "New Adventure: Chapter 6: New") == 0);
    CHECK(counted(&web.marks) == 2 && counted(&web.look_ups) == 1);
    settle();
    CHECK(news_waiting() && news_count("New Adventure") == 1 && news_count("One") == 0);
    CHECK(news_panel(&list).w > 0);

    // It is still there after a restart, but the system does not tell again.
    app_stop();
    app_start(books);
    WAIT_FOR(news_waiting())
    WAIT_FOR(counted(&web.marks) == 3)
    settle();
    CHECK(notices == 1 && counted(&web.look_ups) == 1);
    // What is below the panel does not get the click.
    click_panel(200, 20);
    settle();
    CHECK(!book_update()->title && news_waiting());
    click_panel(40, 20); // the button
    CHECK(!exists(books, "New Adventure/Chapter 6"));
    WAIT_FOR(exists(books, "New Adventure/Chapter 6"))
    settle();
    CHECK(!news_waiting() && news_panel(&list).w <= 0 && news_count("New Adventure") == 1);
    open_manga("New Adventure");
    CHECK(news_count("New Adventure") == 0);
    press(KEY_BACK);
    settle();
    CHECK(ask("SELECT count(*) FROM news") == 0);

    // Not news: a chapter that is on disk, or was read.
    forget_new_chapter();
    check_for_new_chapter();
    CHECK(!news_waiting() && counted(&web.look_ups) == 2);
    char *chapter = fs_join(books, "New Adventure/Chapter 6");
    CHECK(fs_rename(chapter, inside(root, "gone 6")));
    free(chapter);
    ask("UPDATE chapter SET read = 1 WHERE name = 'Chapter 6'");
    forget_new_chapter();
    check_for_new_chapter();
    CHECK(!news_waiting() && counted(&web.look_ups) == 3);
    ask("UPDATE chapter SET read = 0");

    // Without the site: once more after a while. Escape closes the panel for good.
    forget_new_chapter();
    WEB(web.down = true);
    int before = counted(&web.marks);
    press(KEY_F5);
    settle();
    for (int i = 0; i < 300; i++) { // it waits between its attempts
        pass_time(minute / 60);
        SLEEP_MS(2);
        settle();
    }
    CHECK(!news_waiting() && counted(&web.marks) == before);
    WEB(web.down = false);
    pass_time(15 * minute);
    WAIT_FOR(news_waiting())
    settle();
    CHECK(notices == 2);
    press(KEY_BACK);
    settle();
    CHECK(!news_waiting() && news_count("New Adventure") == 1);
    app_stop();
    CHECK(ask("SELECT count(*) FROM news WHERE told") == 1);

    // Downloaded without asking. The panel leads to the manga.
    forget_new_chapter();
    CHECK(ask("SELECT count(*) FROM news") >= 0);
    ask("DELETE FROM news");
    set_updates(true, true);
    app_start(books);
    WAIT_FOR(news_waiting())
    WAIT_FOR(exists(books, "New Adventure/Chapter 6"))
    settle();
    CHECK(news_waiting() && notices == 2);
    CHECK(ask("SELECT count(*) FROM news WHERE asked") == 1);
    click_panel(60, 30);
    settle();
    CHECK(book_update()->title && strcmp(book_update()->title, "New Adventure") == 0);
    CHECK(!news_waiting());
    app_stop();

    // Switched off, it only asks when the user wants it to.
    set_updates(false, false);
    before = counted(&web.marks);
    app_start(books);
    settle();
    CHECK(!redraw_at);
    pass_time(3 * half_day);
    settle();
    CHECK(counted(&web.marks) == before);
    press(KEY_F5);
    WAIT_FOR(counted(&web.marks) == before + 1)
    settle();
    // Deleting a manga takes its news along.
    app_stop();
    ask("INSERT INTO news(offer) SELECT max(id) FROM offer");
    app_start(books);
    WAIT_FOR(news_waiting())
    app_remove("New Adventure", NULL);
    WAIT_FOR(!exists(books, "New Adventure"))
    settle();
    CHECK(!news_waiting());
    app_stop();
    CHECK(ask("SELECT count(*) FROM news") == 0);
    WEB(web.more = false);
}

// Whether that is known about it by now.
static bool is_published(const char *manga, PublicationState state, bool all_here)
{
    draw();
    const StoredPublication *found = publications_find(manga);
    return found ? found->state == state && found->all_here == all_here
                 : state == PUBLICATION_UNKNOWN;
}

static void test_publications(const char *root)
{
    char books[100];
    snprintf(books, sizeof books, "%s/publications", root);
    write_picture(inside(books, "One/Chapter 1"), "1.bmp", RED);
    set_updates(false, false);
    app_start(books);
    settle();
    CHECK(!publications_find("One"));
    for (int i = 1; i <= 2; i++) {
        const char *name = i == 1 ? "New Adventure" : "Volumes";
        paste(i == 1 ? LINK(1) : LINK(2));
        WAIT_FOR(book_update()->title && strcmp(book_update()->title, name) == 0 &&
                 book_update()->chapter_count > 1)
        press(KEY_BACK);
        settle();
    }
    WAIT_FOR(is_published("New Adventure", PUBLICATION_ONGOING, false))
    WAIT_FOR(is_published("Volumes", PUBLICATION_COMPLETED, false))
    CHECK(is_published("One", PUBLICATION_UNKNOWN, false)); // no site has it

    // It is completed later on, with no new chapter. That takes no request of its own.
    WEB(web.completed = true; web.look_ups = 0);
    press(KEY_F5);
    WAIT_FOR(is_published("New Adventure", PUBLICATION_COMPLETED, false))
    CHECK(counted(&web.look_ups) == 0);
    // So it is for a manga that was added before the app kept this.
    settle();
    ask("UPDATE source SET state = 0, last_chapter = NULL, last_volume = NULL");
    press(KEY_F5);
    WAIT_FOR(ask("SELECT count(*) FROM source WHERE state = 2 AND last_chapter = 2.5"
                 " AND last_volume IS NULL") == 1)
    WAIT_FOR(ask("SELECT count(*) FROM source WHERE state = 2 AND last_chapter = 1"
                 " AND last_volume = 2") == 1)
    CHECK(counted(&web.look_ups) == 0);
    settle();

    // The last chapter is not enough, and neither is what there is between it and the first.
    static const char *const parts[] = {"Chapter 2.5", "Chapter 1", "Chapter 2",
                                        "Chapter 10a_ Odd"};
    for (int i = 0; i < 4; i++) {
        char chapter[60];
        snprintf(chapter, sizeof chapter, "New Adventure/%s", parts[i]);
        write_picture(inside(books, chapter), "1.bmp", GREEN);
        press(KEY_F5);
        settle();
        WAIT_FOR(is_published("New Adventure", PUBLICATION_COMPLETED, i == 3))
    }
    // With volumes, both numbers count.
    write_picture(inside(books, "Volumes/Vol. 1 Chapter 1"), "1.bmp", BLUE);
    write_picture(inside(books, "Volumes/Vol. 1 Chapter 2"), "1.bmp", BLUE);
    press(KEY_F5);
    settle();
    CHECK(is_published("Volumes", PUBLICATION_COMPLETED, false));
    write_picture(inside(books, "Volumes/Vol. 2 Chapter 1"), "1.bmp", BLUE);
    press(KEY_F5);
    WAIT_FOR(is_published("Volumes", PUBLICATION_COMPLETED, true))

    // In Spanish there is chapter 3 as well.
    Settings settings = *settings_get();
    snprintf(settings.language, sizeof settings.language, "es-419");
    settings_set(settings);
    WAIT_FOR(is_published("New Adventure", PUBLICATION_COMPLETED, false))
    snprintf(settings.language, sizeof settings.language, "en");
    settings_set(settings);
    WAIT_FOR(is_published("New Adventure", PUBLICATION_COMPLETED, true))

    // Deleting a chapter, and a restart.
    settle();
    app_remove("New Adventure", "Chapter 2");
    WAIT_FOR(is_published("New Adventure", PUBLICATION_COMPLETED, false))
    settle();
    app_stop();
    CHECK(!publications_find("New Adventure"));
    app_start(books);
    WAIT_FOR(is_published("New Adventure", PUBLICATION_COMPLETED, false))
    WAIT_FOR(is_published("Volumes", PUBLICATION_COMPLETED, true))
    // Without the source nobody knows.
    open_manga("New Adventure");
    app_remove_source(0);
    WAIT_FOR(is_published("New Adventure", PUBLICATION_UNKNOWN, false))
    settle();
    app_stop();
    WEB(web.completed = false);
}

static const char *cached(const char *name)
{
    static char path[300];
    char *cache = fs_cache_dir();
    snprintf(path, sizeof path, "%s/pages/%s", cache, name);
    free(cache);
    return path;
}

static int cached_chapters(void)
{
    FsList chapters;
    if (!fs_list(cached(""), &chapters))
        return 0;
    int count = chapters.count;
    fs_list_free(&chapters);
    return count;
}

static void clear_cache(void)
{
    FsList chapters;
    if (!fs_list(cached(""), &chapters))
        return;
    for (int i = 0; i < chapters.count; i++)
        fs_remove_folder(cached(chapters.entries[i].name));
    fs_list_free(&chapters);
}

static void damage(const char *folder, const char *name)
{
    char *path = fs_join(folder, name);
    CHECK(fs_write(path, "not a picture", 13));
    free(path);
}

// Chapters that are not on the disk, or that are but cannot be read.
static void test_online(const char *root)
{
    const int x = WIDTH / 2, y = HEIGHT / 2;
    const float download_x = 868 + 12 - 15; // the button at the end of a row
    static const char manga[] = "New Adventure";
    char books[100], folder[150];
    snprintf(books, sizeof books, "%s/online", root);
    snprintf(folder, sizeof folder, "%s/%s", books, manga);
    fs_make_dirs(books);
    clear_cache();
    WEB(web.pages = web.reports = 0);
    app_start(books);
    Book *book = book_update();
    settle();
    paste(LINK(1));
    WAIT_FOR(book->title && book->listed && book->chapter_count == 4)
    settle();
    CHECK(cached_chapters() == 0);

    // A click reads it, and nothing of that goes to the library.
    press(KEY_HOME);
    press(KEY_ENTER);
    settle();
    CHECK(book->reading == 0 && book->online && !book->damaged && book->page_count == 3);
    CHECK(color_at(x, y, RED) && counted(&web.pages) == 3 && cached_chapters() == 1);
    CHECK(!exists(folder, "Chapter 1") && !book->chapters[0].path && !download_busy(manga));
    WAIT_FOR(counted(&web.reports) == 3)
    press(KEY_RIGHT);
    settle();
    CHECK(color_at(x, y, GREEN) && book->chapters[0].progress.page == 1);
    press(KEY_BACK);
    settle();
    CHECK(book->chapters[0].pages == 3 && book->chapters[0].progress.page == 1);

    // Later on it is still there, also without the site.
    app_stop();
    WEB(web.down = true);
    app_start(books);
    open_manga(manga);
    press(KEY_HOME);
    press(KEY_ENTER);
    settle();
    CHECK(color_at(x, y, GREEN) && book->chapters[0].pages == 3 && counted(&web.pages) == 3);

    // The next one is not. There is a button to try again, which does not turn the page.
    press(KEY_RIGHT);
    settle();
    press(KEY_RIGHT);
    WAIT_FOR(book->reading == 1 && book->pages_listed)
    settle();
    CHECK(book->error && book->page_count == 0 && book->chapters[0].progress.read);
    click_at(x, y + 60);
    settle();
    WAIT_FOR(book->pages_listed)
    CHECK(book->error && book->reading == 1);
    WEB(web.down = false);
    click_at(x, y + 60);
    WAIT_FOR(book->page_count == 3)
    settle();
    CHECK(!book->error && color_at(x, y, RED) && book->reading == 1);

    // What is read to the end is one to go on from, as there is more online.
    press(KEY_END);
    settle();
    press(KEY_LEFT);
    press(KEY_RIGHT);
    settle();
    CHECK(book->chapters[1].progress.read);
    press(KEY_BACK);
    settle();
    CHECK(recent_count() == 1);
    click_at(200, 180);
    settle();
    CHECK(book->reading == 2 && color_at(x, y, RED));
    press(KEY_BACK);
    settle();

    // A page that does not come does not count as read, and can be loaded later.
    WEB(web.broken_page = 2);
    press(KEY_END);
    press(KEY_ENTER);
    settle();
    press(KEY_END);
    WAIT_FOR(book->pages[2].state == PAGE_BROKEN)
    settle();
    CHECK(book->reading == 3 && book->pages[2].error && !book->chapters[3].progress.read);
    press(KEY_LEFT);
    press(KEY_RIGHT);
    settle();
    CHECK(!book->chapters[3].progress.read);
    WEB(web.broken_page = -1);
    click_at(x, y + 50);
    WAIT_FOR(book->pages[2].state == PAGE_LOADED)
    settle();
    CHECK(color_at(x, y, BLUE) && book->chapters[3].progress.read);
    press(KEY_BACK);
    settle();

    // The files in the cache were damaged in the meantime.
    press(KEY_HOME);
    press(KEY_ENTER);
    settle();
    press(KEY_BACK);
    settle();
    FsList chapters;
    CHECK(fs_list(cached(""), &chapters));
    for (int i = 0; i < chapters.count; i++)
        for (int k = 1; k <= 3; k++) {
            char name[100];
            snprintf(name, sizeof name, "%s/%03d.bmp", chapters.entries[i].name, k);
            CHECK(fs_write(cached(name), "x", 1));
        }
    fs_list_free(&chapters);
    WEB(web.pages = 0);
    press(KEY_ENTER);
    settle();
    CHECK(color_at(x, y, RED) && counted(&web.pages) == 3);
    press(KEY_BACK);
    settle();

    // The button downloads it, and does not open it. Pages that were read are not loaded again.
    WEB(web.pages = 0);
    const float row_y = 329; // the first one, below the titles and tags
    click_at(download_x, row_y);
    draw();
    CHECK(book->reading < 0 && download_info(manga, "Chapter 1").state != DOWNLOAD_NONE);
    WAIT_FOR(book->chapters[0].path)
    settle();
    CHECK(exists(folder, "Chapter 1/003.bmp") && counted(&web.pages) == 0);

    // From now on it is read from there.
    WEB(web.down = true);
    clear_cache();
    press(KEY_ENTER);
    settle();
    CHECK(book->reading == 0 && !book->online && color_at(x, y, RED));
    press(KEY_BACK);
    settle();
    WEB(web.down = false);

    // One damaged page comes from the site, and only that one.
    damage(inside(folder, "Chapter 1"), "002.bmp");
    press(KEY_ENTER);
    settle();
    press(KEY_RIGHT);
    settle();
    CHECK(color_at(x, y, GREEN) && book->damaged && book->online && book->page_count == 3);
    CHECK(counted(&web.pages) == 1 && !book->pages[0].online && book->pages[1].online);

    // It can be replaced while it is being read.
    CHECK(app_can_download_again());
    point_at(x + 190, HEIGHT - 84);
    settle();
    click_at(x + 190, HEIGHT - 84);
    draw();
    CHECK(!app_can_download_again() && book->reading == 0);
    WAIT_FOR(!book->damaged)
    settle();
    CHECK(book->reading == 0 && color_at(x, y, GREEN) && book->chapters[0].path);
    CHECK(in_trash("files/Chapter 1.3/002.bmp", "not a picture") ||
          in_trash("files/Chapter 1.4/002.bmp", "not a picture") ||
          in_trash("files/Chapter 1/002.bmp", "not a picture") ||
          in_trash("files/Chapter 1.2/002.bmp", "not a picture"));
    press(KEY_BACK);
    settle();
    WEB(web.down = true);
    press(KEY_ENTER);
    settle();
    CHECK(!book->online && !book->damaged && book->pages[1].state == PAGE_LOADED);
    press(KEY_BACK);
    settle();
    WEB(web.down = false);

    // All of it is gone, but the app does not know yet.
    char away[150];
    snprintf(away, sizeof away, "%s/online away", root);
    CHECK(fs_rename(inside(folder, "Chapter 1"), away));
    CHECK(book->chapters[0].path);
    press(KEY_ENTER);
    settle();
    CHECK(book->reading == 0 && book->damaged && book->online && book->page_count == 3);
    press(KEY_HOME);
    settle();
    CHECK(color_at(x, y, RED));
    press(KEY_BACK);
    settle();

    // A copy from somewhere else may have other pages, so then all of them come from the site.
    write_picture(inside(folder, "Chapter 2.5"), "1.bmp", YELLOW);
    write_picture(inside(folder, "Chapter 2.5"), "2.bmp", YELLOW);
    damage(inside(folder, "Chapter 2.5"), "2.bmp");
    press(KEY_F5);
    settle();
    ask("UPDATE chapter SET origin = NULL");
    press(KEY_F5);
    settle();
    CHECK(book->chapters[2].path && !book->chapters[2].offer);
    app_show_chapter(2);
    settle();
    press(KEY_HOME);
    settle();
    CHECK(book->damaged && book->page_count == 3 && color_at(x, y, RED));
    CHECK(!app_can_download_again()); // it is not ours
    press(KEY_BACK);
    settle();
    // Without the site, what can be read still is.
    WEB(web.down = true);
    clear_cache();
    app_show_chapter(2);
    settle();
    press(KEY_END);
    WAIT_FOR(book->pages[1].state == PAGE_BROKEN)
    settle();
    CHECK(book->page_count == 2 && book->pages[1].error);
    press(KEY_LEFT);
    settle();
    CHECK(color_at(x, y, YELLOW));
    press(KEY_BACK);
    settle();
    WEB(web.down = false);

    // Downloads wait while the user does.
    WEB(web.slow = true);
    app_show_chapter(1);
    WAIT_FOR(book->page_count == 3)
    CHECK(online_is_busy());
    CHECK(download_chapter(manga, book->chapters[3].name, "MangaDex", book->chapters[3].offer->url,
                           book->chapters[3].offer->id));
    for (int i = 0; i < 50; i++) {
        draw();
        SLEEP_MS(1);
    }
    CHECK(download_info(manga, book->chapters[3].name).state == DOWNLOAD_WAITING);
    WEB(web.slow = false);
    WAIT_FOR(book->chapters[3].path)
    settle();
    press(KEY_BACK);
    settle();

    // Only so much is kept: the one that was opened last.
    uint64_t usual = online_limit;
    online_limit = 1;
    SLEEP_MS(20);
    CHECK(cached_chapters() > 0);
    app_show_chapter(0);
    settle();
    WAIT_FOR(cached_chapters() == 1)
    CHECK(color_at(x, y, RED));
    online_limit = usual;
    app_stop();
}

static void remove_downloads(const char *root, const char *books)
{
    static const char *const names[] = {"New Adventure", "Volumes", "_._.._bad_title"};
    static int count;
    char gone[200];
    for (int i = 0; i < 3; i++) {
        char *from = fs_join(books, names[i]);
        snprintf(gone, sizeof gone, "%s/gone %d", root, count++);
        CHECK(fs_rename(from, gone));
        free(from);
    }
}

// The app lies below a title bar that it can be seen through, as on macOS.
static void test_title_bar(const char *root)
{
    const int x = WIDTH / 2, bar = 28, bottom = HEIGHT - 35;
    char books[100];
    snprintf(books, sizeof books, "%s/title bar", root);
    write_picture(inside(books, "One/Chapter 1"), "1.bmp", RED);
    write_picture(inside(books, "One/Chapter 1"), "2.bmp", GREEN);
    write_picture(inside(books, "One/Chapter 1"), "3.bmp", BLUE);
    app_start(books);
    settle();
    CHECK(sidebar_width(&list) == SIDEBAR);
    list.title_bar = bar;
    settle();
    // The bar reaches the top edge, and has room for the buttons. Its items are below those.
    CHECK(sidebar_width(&list) == 80 && near_color(window[2 * list.width + 2], theme.sidebar));
    CHECK(near_color(window[(34 + 5) * list.width + 12], 0x222228));
    pass_time(1000000000);
    app_event(&(Event){.type = EVENT_CLICK, .x = 30, .y = 34 + 62 * SIDE_SETTINGS + 2});
    settle();
    CHECK(typing);
    press(KEY_BACK);

    // Pages begin below it, and the pointer is where they are drawn.
    open_manga("One");
    press(KEY_HOME);
    press(KEY_ENTER);
    press(KEY_1);
    settle();
    Book *book = book_update();
    CHECK(book->reading == 0 && list.height == HEIGHT && list.title_bar == bar);
    CHECK(color_at(x, bar + 2, RED) && color_at(x, HEIGHT - 2, RED));
    CHECK(color_at(x, 0, theme.reader_background) && color_at(x, bar - 1, theme.reader_background));
    click_at(x, 10);
    settle();
    CHECK(color_at(x, HEIGHT / 2, RED));
    click_at(x, HEIGHT / 2);
    settle();
    CHECK(color_at(x, HEIGHT / 2, GREEN));
    click_shown(690, bottom); // the end of the track
    CHECK(color_at(x, HEIGHT / 2, BLUE));
    press(KEY_HELP); // also darkens what is behind the title bar
    settle();
    CHECK(!color_at(2, 2, theme.reader_background));
    press(KEY_BACK);

    // It goes away in full screen.
    list.title_bar = 0;
    settle();
    CHECK(color_at(x, 2, BLUE));
    press(KEY_BACK);
    settle();
    CHECK(sidebar_width(&list) == SIDEBAR);

    // Glass fills the edge of the window as well, and only the side next to the screen shows.
    list.title_bar = bar;
    list.full_bars = true;
    for (int right = 0; right < 2; right++) {
        write_config("config", right ? "theme = Glass\nsidebar-side = right\n" : "theme = Glass\n");
        wait_for_config();
        float w = right ? SIDEBAR : 80, width = (float)list.width;
        CHECK(sidebar_width(&list) == w);
        int glass = 0;
        while (glass < list.count && list.quads[glass].kind != QUAD_GLASS)
            glass++;
        CHECK(glass < list.count);
        Quad q = list.quads[glass];
        CHECK(q.radius == 0 && q.y < -10 && q.y + q.h > HEIGHT + 10);
        CHECK(right ? q.x == width - w && q.x + q.w > width + 10 : q.x < -10 && q.x + q.w == w);
    }
    list.full_bars = false;
    write_config("config", NULL);
    wait_for_config();
    list.title_bar = 0;
    app_stop();
}

int main(void)
{
    test_order();
    test_offers();
    test_json();
    test_icons();
    test_words();
    test_textbox();
    test_fonts();

    char root[64];
    snprintf(root, sizeof root, "app-test-%llx", (unsigned long long)time(NULL));
    char cache[80], books[80];
    snprintf(cache, sizeof cache, "%s/cache", root);
    snprintf(books, sizeof books, "%s/library", root);
    fs_make_dirs(cache);
    test_webp(inside(root, "webp"));
    test_jpeg();
    SET_ENV("XDG_CACHE_HOME", cache); // Linux
    SET_ENV("HOME", cache);           // macOS
    SET_ENV("USERPROFILE", cache);
    SET_ENV("LOCALAPPDATA", cache);   // Windows
    SET_ENV("XDG_CONFIG_HOME", cache);
    SET_ENV("APPDATA", cache);
    SET_ENV("XDG_DATA_HOME", cache);
    test_typed_folders();
    Settings settings = *settings_get(); // only where it is about that
    settings.no_updates = true;
    settings_set(settings);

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

    char *data = fs_data_dir();
    fs_make_dirs(data);
    free(data);
    write_old_database(books);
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

    test_sources();

    char *book = fs_join(books, "A book");
    write_book(book);
    press(KEY_F5);
    settle();
    test_reading(book);
    test_downloads(books);
    free(book);

    test_remembering(books);
    remove_downloads(root, books);
    press(KEY_F5);
    settle();
    test_search(books);
    remove_downloads(root, books);

    // Many more manga, found by a rescan. Far away covers must be let go.
    for (int i = 0; i < 300; i++) {
        char name[32];
        snprintf(name, sizeof name, "Z %d", i);
        write_picture(inside(books, name), "1.bmp", i == 299 ? 0xC000C0 : 0x406080);
    }
    press(KEY_F5);
    library = settle();
    CHECK(library->count == 307);
    CHECK(library_find("B 10")->cover.width); // not one of those to continue
    press(KEY_END);
    library = settle();
    CHECK(on_screen(0xC000C0)); // Z 299 is last, and its cover is there
    CHECK(!library_find("B 10")->cover.width);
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
    test_library_folder(root);
    test_deleting(root);
    test_memory(root);
    test_quiet(root);
    test_recent(root);
    test_late_recent(root);
    test_sidebar(root);
    test_tags(root);
    test_smooth_scrolling(root);
    test_config(root);
    test_glass(root);
    test_system_glass(root);
    test_last_frame();
    test_touch(root);
    test_pinching(root);
    test_panels(root);
    test_title_bar(root);
    test_covers(root);
    test_lost_pictures(root);
    test_archives(root);
    test_titles(root);
    test_chosen_titles(root);
    test_updates(root);
    test_publications(root);
    test_online(root);
    draw_list_free(&list);
    puts("ok");
    return EXIT_SUCCESS;
}
