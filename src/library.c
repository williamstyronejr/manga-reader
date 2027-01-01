#include "library.h"
#include "chapter.h"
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
    uint64_t picture;
    uint32_t *pixels; // NULL also if the cover on show is still the right one
    uint32_t glow[GLOW_W * GLOW_H]; // of these
} Result;

typedef struct {
    int index;
    char *path;
    uint64_t shown; // the picture that the cover on show is from, or 0
} Job;

static struct {
    Library view;       // main thread only
    char *cache_dir;    // fixed while threads run
    int kept_first, kept_last; // main thread only
    int also[MAX_ALSO_WANTED]; // the same, see library_want_also
    int also_count;
    // Main thread only. While set, the list is about to be replaced, so nothing
    // may be queued: its position in the new list would be different.
    bool scanning;
    StoredNames chosen; // main thread only

    Mutex lock; // guards everything below
    Condition work;
    bool quit;
    int generation; // goes up with every scan; older results are thrown away
    bool scan;
    Job queue[QUEUE_SIZE]; // most wanted first
    int queued;
    Result *results;

    Thread threads[MAX_WORKERS];
    int thread_count;
} lib = {.lock = MUTEX_INIT, .work = CONDITION_INIT};

static char *copy_text(const char *text)
{
    size_t size = strlen(text) + 1;
    char *copy = malloc(size);
    return copy ? memcpy(copy, text, size) : NULL;
}

// ---------------------------------------------------------------- Background

static const char *first_picture(const FsList *list)
{
    const char *best = NULL;
    for (int i = 0; i < list->count; i++) {
        const FsEntry *e = &list->entries[i];
        if (e->is_dir || !picture_is_supported(e->name))
            continue;
        if (!best)
            best = e->name;
        if (picture_is_cover(e->name))
            return e->name;
    }
    return best;
}

static void load_manga(const char *folder, uint64_t shown, Result *result)
{
    FsList list;
    if (!fs_list(folder, &list))
        return;
    int pages = 0;
    for (int i = 0; i < list.count; i++)
        pages += !list.entries[i].is_dir && picture_is_supported(list.entries[i].name) &&
                 !picture_is_cover(list.entries[i].name);
    const char *name = first_picture(&list);
    char *picture = name ? fs_join(folder, name) : NULL, *inside = NULL;
    chapter_keep(&list);
    result->chapters = list.count;
    // No cover next to the chapters: use the first page there is.
    for (int i = 0; i < list.count && !picture; i++) {
        bool archive = !list.entries[i].is_dir;
        char *chapter = fs_join(folder, list.entries[i].name);
        FsList files;
        if (chapter && chapter_list_pages(chapter, archive, &files)) {
            name = first_picture(&files);
            if (name && archive) {
                inside = copy_text(name);
                picture = inside ? chapter : NULL;
            } else if (name) {
                picture = fs_join(chapter, name);
            }
            fs_list_free(&files);
        }
        if (picture != chapter)
            free(chapter);
    }
    if (result->chapters == 0 && pages)
        result->chapters = 1; // pages directly in the folder
    fs_list_free(&list);
    if (picture) {
        result->picture = cover_id(picture);
        if (!result->picture || result->picture != shown)
            result->pixels = cover_load(picture, inside, result->picture, lib.cache_dir);
        if (result->pixels)
            cover_shrink(result->pixels, COVER_W, COVER_H, result->glow, GLOW_W, GLOW_H);
    }
    free(inside);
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
        Job job = {.index = -1};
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
                load_manga(job.path, job.shown, result);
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

static void cut_queue(int length) // with the lock held
{
    while (lib.queued > length) {
        Job *job = &lib.queue[--lib.queued];
        lib.view.manga[job->index].state = MANGA_UNLOADED;
        free(job->path);
    }
}

// Puts a manga at this place in the queue, and moves the place on by one, unless it is
// loaded or a thread has it already. Returns whether it is new there. With the lock held.
static bool enqueue(int index, int *place)
{
    Manga *manga = &lib.view.manga[index];
    Job job = {.index = index};
    int from = *place;
    bool is_new = manga->state == MANGA_UNLOADED;
    if (is_new) {
        if (*place == QUEUE_SIZE)
            return false;
        cut_queue(QUEUE_SIZE - 1);
        job.path = fs_join(lib.view.path, manga->title);
        job.shown = manga->cover.width ? manga->picture : 0;
        manga->state = MANGA_LOADING;
        from = lib.queued++;
    } else {
        while (from < lib.queued && lib.queue[from].index != index)
            from++;
        if (from == lib.queued)
            return false;
        job = lib.queue[from];
    }
    memmove(&lib.queue[*place + 1], &lib.queue[*place],
            (size_t)(from - *place) * sizeof *lib.queue);
    lib.queue[(*place)++] = job;
    return is_new;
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
    cut_queue(0);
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
    store_free_names(&lib.chosen);
    lib.thread_count = 0;
    lib.quit = false; // the tests start over
}

void library_rescan(void)
{
    lib.view.state = LIBRARY_SCANNING;
    mutex_lock(&lib.lock);
    cut_queue(0);
    lib.generation++;
    lib.scan = lib.scanning = true;
    mutex_unlock(&lib.lock);
    condition_wake_all(&lib.work);
}

// What is under way has to start over, because the positions in the list change.
static void interrupt_loading(void)
{
    mutex_lock(&lib.lock);
    cut_queue(0);
    lib.generation++;
    mutex_unlock(&lib.lock);
    for (int i = 0; i < lib.view.count; i++)
        if (lib.view.manga[i].state == MANGA_LOADING) {
            lib.view.manga[i].state = MANGA_UNLOADED;
            lib.view.manga[i].outdated = false;
        }
}

const char *manga_name(const Manga *manga)
{
    return manga->chosen ? manga->chosen : manga->title;
}

const char *library_name(const char *title)
{
    const Manga *manga = library_find(title);
    return manga ? manga_name(manga) : title;
}

static int compare_manga(const void *left, const void *right)
{
    const Manga *a = left, *b = right;
    int order = fs_natural_compare(manga_name(a), manga_name(b));
    return order ? order : strcmp(a->title, b->title);
}

static void sort_manga(void)
{
    if (lib.view.count)
        qsort(lib.view.manga, (size_t)lib.view.count, sizeof *lib.view.manga, compare_manga);
}

static const char *chosen_for(const StoredNames *chosen, const char *title)
{
    int low = 0, high = chosen->title_count;
    while (low < high) {
        int middle = (low + high) / 2, order = strcmp(title, chosen->titles[middle].manga);
        if (order == 0)
            return chosen->titles[middle].title;
        if (order < 0)
            high = middle;
        else
            low = middle + 1;
    }
    return NULL;
}

void library_set_names(StoredNames chosen)
{
    bool changed = false;
    for (int i = 0; i < lib.view.count; i++) {
        Manga *manga = &lib.view.manga[i];
        const char *name = chosen_for(&chosen, manga->title);
        changed = changed || !name != !manga->chosen ||
                  (name && strcmp(name, manga->chosen) != 0);
        manga->chosen = name;
    }
    store_free_names(&lib.chosen);
    lib.chosen = chosen;
    if (!changed)
        return;
    lib.view.serial++;
    if (lib.scanning)
        return; // the new list gets sorted
    interrupt_loading();
    sort_manga();
    // Covers can be anywhere now. The next library_want lets go of those far away.
    lib.kept_first = 0;
    lib.kept_last = lib.view.count;
}

static void take_scan(Result *result)
{
    free_manga();
    lib.scanning = false;
    lib.view.serial++;
    lib.view.state = result->found ? LIBRARY_READY : LIBRARY_MISSING;
    int capacity = result->list.count;
    lib.view.manga = capacity ? calloc((size_t)capacity, sizeof *lib.view.manga) : NULL;
    for (int i = 0; lib.view.manga && i < capacity; i++) {
        FsEntry *entry = &result->list.entries[i];
        if (!entry->is_dir)
            continue;
        Manga *manga = &lib.view.manga[lib.view.count++];
        manga->title = entry->name;
        manga->chosen = chosen_for(&lib.chosen, manga->title);
        entry->name = NULL; // now ours
    }
    if (lib.chosen.title_count)
        sort_manga();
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
    manga->known = true;
    manga->chapters = result->chapters;
    if (manga->cover.width && result->picture && result->picture == manga->picture)
        return;
    image_free(&manga->cover);
    manga->cover = (Image){0};
    manga->picture = result->picture;
    if (result->pixels) {
        manga->cover = (Image){.width = COVER_W, .height = COVER_H, .pixels = result->pixels};
        memcpy(manga->glow, result->glow, sizeof manga->glow);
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
    else if (manga)
        manga->state = MANGA_UNLOADED;
}

void library_pictures_lost(void)
{
    for (int i = 0; i < lib.view.count; i++) {
        Manga *manga = &lib.view.manga[i];
        if (!manga->cover.texture)
            continue;
        image_free(&manga->cover);
        if (manga->state == MANGA_LOADING)
            manga->outdated = true; // it may not bring the cover, as it was there already
        else
            manga->state = MANGA_UNLOADED;
    }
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
    interrupt_loading(); // those behind it move up
    lib.view.serial++;
    free(manga->title);
    image_free(&manga->cover);
    memmove(manga, manga + 1, (size_t)(--lib.view.count - index) * sizeof *manga);
    lib.kept_first -= index < lib.kept_first;
}

void library_want_also(const int *places, int count)
{
    lib.also_count = count < MAX_ALSO_WANTED ? count : MAX_ALSO_WANTED;
    for (int i = 0; i < lib.also_count; i++)
        lib.also[i] = places[i];
}

static bool is_also_wanted(int index)
{
    for (int i = 0; i < lib.also_count; i++)
        if (lib.also[i] == index)
            return true;
    return false;
}

void library_want(const int *only, int first, int last, int keep_first, int keep_last)
{
    if (lib.scanning) {
        lib.also_count = 0;
        return;
    }
    int next = keep_first;
    for (int i = lib.kept_first; i < lib.kept_last && i < lib.view.count; i++) {
        Manga *manga = &lib.view.manga[i];
        while (next < keep_last && (only ? only[next] : next) < i)
            next++;
        bool keep = (next < keep_last && (only ? only[next] : next) == i) || is_also_wanted(i);
        if (!keep && manga->state != MANGA_LOADING && manga->cover.width) {
            image_free(&manga->cover);
            manga->cover = (Image){0};
            manga->state = MANGA_UNLOADED;
            manga->known = false;
        }
    }
    // Covers that were still loading when they went out of range stay on the
    // books, so that they are dropped by a later call.
    int low = lib.view.count, high = 0;
    if (keep_first < keep_last) {
        low = only ? only[keep_first] : keep_first;
        high = (only ? only[keep_last - 1] : keep_last - 1) + 1;
    }
    for (int i = lib.kept_first; i < lib.kept_last && i < lib.view.count; i++)
        if (lib.view.manga[i].state != MANGA_UNLOADED) {
            low = i < low ? i : low;
            high = i + 1 > high ? i + 1 : high;
        }
    for (int i = 0; i < lib.also_count; i++) {
        low = lib.also[i] < low ? lib.also[i] : low;
        high = lib.also[i] + 1 > high ? lib.also[i] + 1 : high;
    }
    lib.kept_first = low;
    lib.kept_last = high;

    mutex_lock(&lib.lock);
    int place = 0;
    bool news = false;
    for (int i = 0; i < lib.also_count; i++)
        news = enqueue(lib.also[i], &place) || news;
    lib.also_count = 0;
    for (int i = first; i < last; i++)
        news = enqueue(only ? only[i] : i, &place) || news;
    cut_queue(place); // the rest is not wanted any more
    mutex_unlock(&lib.lock);
    if (news)
        condition_wake_all(&lib.work);
}
