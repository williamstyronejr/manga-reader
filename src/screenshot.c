#include "screenshot.h"
#include "app.h"
#include "book.h"
#include "config.h"
#include "fs.h"
#include "library.h"
#include "platform_internal.h"
#include "render_cpu.h"
#include "store.h"
#include "thread.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STBI_WRITE_NO_STDIO
#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include <stb_image_write.h>
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#define PATIENCE_NS 15000000000u // for everything to load

static bool is_loading(void)
{
    const Library *library = library_update();
    bool loading = library->state == LIBRARY_SCANNING;
    for (int i = 0; i < library->count; i++)
        loading = loading || library->manga[i].state == MANGA_LOADING;
    const Book *book = book_update();
    loading = loading || (book->title && !book->listed) ||
              (book->reading >= 0 && !book->pages_listed);
    for (int i = 0; i < book->page_count; i++)
        loading = loading || book->pages[i].state == PAGE_LOADING;
    return loading || store_is_loading_recent();
}

// Draws until nothing moves and everything on screen is there, or it takes too long.
static void settle(int width, int height)
{
    uint64_t end = plat_now_ns() + PATIENCE_NS;
    for (int quiet = 0; quiet < 3 && plat_now_ns() < end;) {
        plat_build_frame(width, height, 1);
        uint64_t later = plat.redraw_at; // a message going away is not worth waiting for
        plat.redraw_at = 0;
        thread_sleep(10);
        plat_check_wake();
        plat.redraw_at = later;
        quiet = plat.dirty || is_loading() ? 0 : quiet + 1;
    }
}

// Goes where the screen with this name is. Returns NULL, or why it cannot.
static const char *go_to(const char *screen, int width, int height)
{
    if (strcmp(screen, "library") == 0)
        return NULL;
    if (strcmp(screen, "search") == 0) {
        app_show_search(NULL, false);
    } else if (strcmp(screen, "tags") == 0) {
        app_show_tags();
    } else if (strcmp(screen, "settings") == 0) {
        app_show_settings();
    } else if (strcmp(screen, "menu") == 0) {
        app_event(&(Event){.type = EVENT_KEY, .key = KEY_L}); // the languages
    } else if (strcmp(screen, "manga") == 0 || strcmp(screen, "reader") == 0) {
        const Library *library = library_update();
        const char *title = NULL;
        for (int i = 0; i < library->count && !title; i++)
            if (library->manga[i].chapters > 0)
                title = library->manga[i].title;
        if (!title)
            return "there is no manga with chapters in the library";
        app_show_manga(title);
        settle(width, height);
        if (strcmp(screen, "manga") == 0)
            return NULL;
        const Book *book = book_update();
        int chapter = 0;
        while (chapter < book->chapter_count && !book->chapters[chapter].path)
            chapter++;
        if (chapter == book->chapter_count)
            return "there is no chapter to read";
        app_show_chapter(chapter);
    } else {
        return "there is no such screen";
    }
    return NULL;
}

typedef struct {
    unsigned char *data;
    size_t size;
} File;

static void append(void *context, void *data, int size)
{
    File *file = context;
    unsigned char *grown = realloc(file->data, file->size + (size_t)size);
    if (!grown)
        return;
    memcpy(grown + file->size, data, (size_t)size);
    file->data = grown;
    file->size += (size_t)size;
}

static bool save(const char *path, const DrawList *list)
{
    size_t count = (size_t)list->width * (size_t)list->height;
    uint32_t *pixels = malloc(count * sizeof *pixels);
    unsigned char *rgb = malloc(count * 3);
    File file = {0};
    if (pixels && rgb) {
        cpu_render(list, pixels, list->width);
        for (size_t i = 0; i < count; i++)
            for (int k = 0; k < 3; k++)
                rgb[i * 3 + (size_t)k] = (unsigned char)(pixels[i] >> (16 - 8 * k));
        stbi_write_png_to_func(append, &file, list->width, list->height, 3, rgb, list->width * 3);
    }
    free(pixels);
    free(rgb);
    bool ok = file.size && fs_write(path, file.data, file.size);
    free(file.data);
    return ok;
}

bool screenshot(const char *file, const char *screen, int width, int height, const char *library)
{
    static const AppDesc app = {.draw = app_draw, .event = app_event};
    plat = (Platform){.app = &app};
    app_pretend();
    app_start(library);
    settle(width, height);
    const char *problem = go_to(screen, width, height);
    if (!problem) {
        settle(width, height);
        if (!save(file, &plat.list))
            problem = "the file cannot be written";
    }
    app_stop();
    draw_list_free(&plat.list);
    if (problem)
        fprintf(stderr, "manga-reader: no screenshot: %s\n", problem);
    else
        printf("Drawn: %s\n", file);
    return !problem;
}
