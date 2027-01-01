#include "remove.h"
#include "download.h"
#include "fs.h"
#include "platform.h"
#include "thread.h"
#include "trash.h"

#include <stdlib.h>
#include <string.h>

typedef struct Item {
    struct Item *next;
    Removal what; // the names stay as they are
    bool done;
} Item;

static struct {
    char *library; // fixed while the thread runs
    Thread thread; // started when first needed
    bool running;  // main thread only

    Mutex lock; // guards everything below
    Condition work;
    bool quit;
    Item *items; // in the order they were asked for
} r = {.lock = MUTEX_INIT, .work = CONDITION_INIT};

static char *copy_text(const char *text)
{
    size_t size = strlen(text) + 1;
    char *copy = malloc(size);
    return copy ? memcpy(copy, text, size) : NULL;
}

// ---------------------------------------------------------------- Background

const char remove_not_there[] = "it is not there any more";

static const char *put_away(const Removal *what)
{
    while (download_is_inside(what->manga, what->chapter))
        thread_sleep(10);
    char *manga = fs_join(r.library, what->manga);
    char *path = manga && what->chapter ? fs_join(manga, what->chapter) : manga;
    uint64_t size, modified;
    const char *error = !path                               ? "Out of memory"
                        : !fs_stat(path, &size, &modified) ? remove_not_there
                        : !trash_put(path)                 ? "the system did not allow it"
                                                           : NULL;
    if (path != manga)
        free(path);
    free(manga);
    return error;
}

THREAD_FUNCTION(remover)
{
    (void)arg;
    mutex_lock(&r.lock);
    for (;;) {
        Item *item = r.items;
        while (item && item->done)
            item = item->next;
        if (!item && r.quit)
            break;
        if (!item) {
            condition_wait(&r.work, &r.lock);
            continue;
        }
        mutex_unlock(&r.lock);
        const char *error = put_away(&item->what);
        mutex_lock(&r.lock);
        item->what.error = error;
        item->done = true;
        mutex_unlock(&r.lock);
        plat_wake();
        mutex_lock(&r.lock);
    }
    mutex_unlock(&r.lock);
    return 0;
}

// ---------------------------------------------------------------- Main thread

void remove_start(const char *library_path)
{
    r.library = copy_text(library_path);
}

void remove_stop(void)
{
    if (r.running) {
        mutex_lock(&r.lock);
        r.quit = true;
        mutex_unlock(&r.lock);
        condition_wake_all(&r.work);
        thread_join(r.thread);
        r.running = r.quit = false;
    }
    free(r.library);
    r.library = NULL;
}

void remove_add(const char *manga, const char *chapter)
{
    if (!r.running && r.library)
        r.running = thread_start(&r.thread, remover, NULL);
    Item *item = r.running && !remove_is_going(manga, chapter) ? calloc(1, sizeof *item) : NULL;
    if (!item)
        return;
    item->what.manga = copy_text(manga);
    item->what.chapter = chapter ? copy_text(chapter) : NULL;
    if (!item->what.manga || (chapter && !item->what.chapter)) {
        remove_free(&item->what);
        free(item);
        return;
    }
    mutex_lock(&r.lock);
    Item **link = &r.items;
    while (*link)
        link = &(*link)->next;
    *link = item;
    mutex_unlock(&r.lock);
    condition_wake_all(&r.work);
}

bool remove_is_going(const char *manga, const char *chapter)
{
    bool going = false;
    mutex_lock(&r.lock);
    for (const Item *item = r.items; item && !going; item = item->next)
        going = strcmp(item->what.manga, manga) == 0 &&
                (!item->what.chapter || (chapter && strcmp(item->what.chapter, chapter) == 0));
    mutex_unlock(&r.lock);
    return going;
}

bool remove_take(Removal *removal)
{
    mutex_lock(&r.lock);
    Item *item = r.items;
    bool done = item && item->done;
    if (done) {
        r.items = item->next;
        *removal = item->what;
    }
    mutex_unlock(&r.lock);
    if (done)
        free(item);
    return done;
}

void remove_free(Removal *removal)
{
    free(removal->manga);
    free(removal->chapter);
    *removal = (Removal){0};
}
