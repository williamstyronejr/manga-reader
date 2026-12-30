#include "library.h"
#include "cover.h"
#include "fs.h"
#include "picture.h"
#include "platform.h"
#include "thread.h"

#include <stdlib.h>
#include <string.h>

enum { MAX_WORKERS = 4, QUEUE_SIZE = 256 };

typedef struct Result {
    struct Result *next;
    int generation;
    bool is_scan;
    // scan
    bool found;
    FsList list;
    // one manga
    int index;
    int chapters;
    uint32_t *pixels;
} Result;

typedef struct {
    int index;
    char *path;
} Job;

static struct {
    Library view;       // main thread only
    char *cache_dir;    // fixed while threads run
    int kept_first, kept_last; // main thread only
    // Main thread only. While set, the list is about to be replaced, so nothing
    // may be queued: its position in the new list would be different.
    bool scanning;

    Mutex lock; // guards everything below
    Condition work;
    bool quit;
    int generation; // goes up with every scan; older results are thrown away
    bool scan;
    Job queue[QUEUE_SIZE]; // rebuilt every time the view moves
    int queued;
    Result *results;

    Thread threads[MAX_WORKERS];
    int thread_count;
} lib = {.lock = MUTEX_INIT, .work = CONDITION_INIT};

// ---------------------------------------------------------------- Background

static char *first_picture(const char *folder, const FsList *list)
{
    const char *best = NULL;
    for (int i = 0; i < list->count; i++) {
        const FsEntry *e = &list->entries[i];
        if (e->is_dir || !picture_is_supported(e->name))
            continue;
        if (!best)
            best = e->name;
        if (picture_is_cover(e->name)) {
            best = e->name;
            break;
        }
    }
    return best ? fs_join(folder, best) : NULL;
}

static void load_manga(const char *folder, Result *result)
{
    FsList list;
    if (!fs_list(folder, &list))
        return;
    char *picture = first_picture(folder, &list);
    for (int i = 0; i < list.count; i++) {
        if (!list.entries[i].is_dir)
            continue;
        result->chapters++;
        if (picture)
            continue;
        // No cover next to the chapters: use the first page there is.
        char *chapter = fs_join(folder, list.entries[i].name);
        FsList pages;
        if (chapter && fs_list(chapter, &pages)) {
            picture = first_picture(chapter, &pages);
            fs_list_free(&pages);
        }
        free(chapter);
    }
    int pages = 0;
    for (int i = 0; i < list.count; i++)
        pages += !list.entries[i].is_dir && picture_is_supported(list.entries[i].name) &&
                 !picture_is_cover(list.entries[i].name);
    if (result->chapters == 0 && pages)
        result->chapters = 1; // pages directly in the folder
    fs_list_free(&list);
    if (picture)
        result->pixels = cover_load(picture, lib.cache_dir);
    free(picture);
}

static void free_result(Result *result)
{
    fs_list_free(&result->list);
    free(result->pixels);
    free(result);
}

THREAD_FUNCTION(worker)
{
    (void)arg;
    thread_lower_priority();
    mutex_lock(&lib.lock);
    while (!lib.quit) {
        Job job = {-1, NULL};
        bool scan = lib.scan;
        if (scan) {
            lib.scan = false;
        } else if (lib.queued) {
            job = lib.queue[0];
            memmove(lib.queue, lib.queue + 1, (size_t)--lib.queued * sizeof *lib.queue);
        } else {
            condition_wait(&lib.work, &lib.lock);
            continue;
        }
        int generation = lib.generation;
        mutex_unlock(&lib.lock);

        Result *result = calloc(1, sizeof *result);
        if (result) {
            result->generation = generation;
            result->is_scan = scan;
            result->index = job.index;
            if (scan)
                result->found = fs_list(lib.view.path, &result->list);
            else if (job.path)
                load_manga(job.path, result);
        }
        free(job.path);

        mutex_lock(&lib.lock);
        if (result) {
            result->next = lib.results;
            lib.results = result;
            mutex_unlock(&lib.lock);
            plat_wake();
            mutex_lock(&lib.lock);
        }
    }
    mutex_unlock(&lib.lock);
    return 0;
}

// ---------------------------------------------------------------- Main thread

static void clear_queue(void) // with the lock held
{
    for (int i = 0; i < lib.queued; i++) {
        lib.view.manga[lib.queue[i].index].state = MANGA_UNLOADED;
        free(lib.queue[i].path);
    }
    lib.queued = 0;
}

static void free_manga(void)
{
    for (int i = 0; i < lib.view.count; i++) {
        free(lib.view.manga[i].title);
        image_free(&lib.view.manga[i].cover);
    }
    free(lib.view.manga);
    lib.view.manga = NULL;
    lib.view.count = 0;
    lib.kept_first = lib.kept_last = 0;
}

void library_start(const char *path)
{
    lib.view.path = path;
    lib.view.state = LIBRARY_SCANNING;
    lib.cache_dir = fs_cache_dir();
    if (lib.cache_dir)
        fs_make_dirs(lib.cache_dir);
    lib.scan = lib.scanning = true;

    int wanted = cpu_count() - 1; // leave one for drawing
    wanted = wanted < 1 ? 1 : wanted > MAX_WORKERS ? MAX_WORKERS : wanted;
    while (lib.thread_count < wanted &&
           thread_start(&lib.threads[lib.thread_count], worker, NULL))
        lib.thread_count++;
}

void library_stop(void)
{
    mutex_lock(&lib.lock);
    lib.quit = true;
    clear_queue();
    mutex_unlock(&lib.lock);
    condition_wake_all(&lib.work);
    for (int i = 0; i < lib.thread_count; i++)
        thread_join(lib.threads[i]);
    while (lib.results) {
        Result *next = lib.results->next;
        free_result(lib.results);
        lib.results = next;
    }
    free_manga();
    free(lib.cache_dir);
    lib.cache_dir = NULL;
    lib.thread_count = 0;
    lib.quit = false; // the tests start over
}

void library_rescan(void)
{
    lib.view.state = LIBRARY_SCANNING;
    mutex_lock(&lib.lock);
    clear_queue();
    lib.generation++;
    lib.scan = lib.scanning = true;
    mutex_unlock(&lib.lock);
    condition_wake_all(&lib.work);
}

static void take_scan(Result *result)
{
    free_manga();
    lib.scanning = false;
    lib.view.state = result->found ? LIBRARY_READY : LIBRARY_MISSING;
    int capacity = result->list.count;
    lib.view.manga = capacity ? calloc((size_t)capacity, sizeof *lib.view.manga) : NULL;
    for (int i = 0; lib.view.manga && i < capacity; i++) {
        FsEntry *entry = &result->list.entries[i];
        if (!entry->is_dir)
            continue;
        lib.view.manga[lib.view.count++].title = entry->name;
        entry->name = NULL; // now ours
    }
}

static void take_manga(Result *result)
{
    Manga *manga = &lib.view.manga[result->index];
    if (manga->outdated) {
        manga->outdated = false;
        manga->state = MANGA_UNLOADED;
        return;
    }
    manga->state = MANGA_LOADED;
    manga->chapters = result->chapters;
    if (result->pixels) {
        image_free(&manga->cover);
        manga->cover = (Image){.width = COVER_W, .height = COVER_H, .pixels = result->pixels};
        manga->fade = 0;
        result->pixels = NULL;
    }
}

Library *library_update(void)
{
    mutex_lock(&lib.lock);
    Result *results = lib.results;
    lib.results = NULL;
    int generation = lib.generation;
    mutex_unlock(&lib.lock);

    while (results) {
        Result *next = results->next;
        if (results->generation == generation) {
            if (results->is_scan)
                take_scan(results);
            else if (results->index < lib.view.count)
                take_manga(results);
        }
        free_result(results);
        results = next;
    }
    return &lib.view;
}

const char *library_path(void)
{
    return lib.view.path;
}

Manga *library_find(const char *title)
{
    for (int i = 0; i < lib.view.count; i++)
        if (strcmp(lib.view.manga[i].title, title) == 0)
            return &lib.view.manga[i];
    return NULL;
}

void library_reload(const char *title)
{
    Manga *manga = library_find(title);
    if (manga && manga->state == MANGA_LOADING)
        manga->outdated = true;
    if (!manga || manga->state != MANGA_LOADED)
        return;
    image_free(&manga->cover);
    manga->cover = (Image){0};
    manga->state = MANGA_UNLOADED;
}

void library_remove(const char *title)
{
    if (lib.scanning) { // may have been seen just before
        library_rescan();
        return;
    }
    Manga *manga = library_find(title);
    if (!manga)
        return;
    int index = (int)(manga - lib.view.manga);
    // Those behind it get other positions, so what is under way has to start over.
    mutex_lock(&lib.lock);
    clear_queue();
    lib.generation++;
    mutex_unlock(&lib.lock);
    for (int i = 0; i < lib.view.count; i++)
        if (lib.view.manga[i].state == MANGA_LOADING) {
            lib.view.manga[i].state = MANGA_UNLOADED;
            lib.view.manga[i].outdated = false;
        }
    free(manga->title);
    image_free(&manga->cover);
    memmove(manga, manga + 1, (size_t)(--lib.view.count - index) * sizeof *manga);
    lib.kept_first -= index < lib.kept_first;
}

void library_want(int first, int last, int keep_first, int keep_last)
{
    if (lib.scanning)
        return;
    for (int i = lib.kept_first; i < lib.kept_last && i < lib.view.count; i++) {
        Manga *manga = &lib.view.manga[i];
        if ((i < keep_first || i >= keep_last) && manga->state == MANGA_LOADED &&
            manga->cover.width) {
            image_free(&manga->cover);
            manga->state = MANGA_UNLOADED;
        }
    }
    // Covers that were still loading when they went out of range stay on the
    // books, so that they are dropped by a later call.
    int low = keep_first, high = keep_last;
    for (int i = lib.kept_first; i < lib.kept_last && i < lib.view.count; i++)
        if (lib.view.manga[i].state != MANGA_UNLOADED) {
            low = i < low ? i : low;
            high = i + 1 > high ? i + 1 : high;
        }
    lib.kept_first = low;
    lib.kept_last = high;

    mutex_lock(&lib.lock);
    clear_queue();
    for (int i = first; i < last && lib.queued < QUEUE_SIZE; i++) {
        Manga *manga = &lib.view.manga[i];
        if (manga->state != MANGA_UNLOADED)
            continue;
        manga->state = MANGA_LOADING;
        lib.queue[lib.queued++] = (Job){i, fs_join(lib.view.path, manga->title)};
    }
    bool work = lib.queued > 0;
    mutex_unlock(&lib.lock);
    if (work)
        condition_wake_all(&lib.work);
}
