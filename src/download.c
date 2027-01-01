#include "download.h"
#include "fetch.h"
#include "fs.h"
#include "picture.h"
#include "platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { WORKERS = 4, ATTEMPTS = 4 };

typedef enum { WAITING, STARTING, LOADING, FINISHING, DONE, FAILED } State;
typedef enum { PAGE_TO_DO, PAGE_TAKEN, PAGE_DONE } PageState;

// A look-up, or a chapter.
typedef struct Item {
    struct Item *next;
    // These stay as they are.
    char *link;
    char language[16];
    // The rest is guarded by the lock, unless the state says that only one thread
    // is busy with it: STARTING and FINISHING.
    DownloadResult result; // where it is described
    State state;
    bool cancelled;
    bool found;       // look-ups: only the folder is missing
    bool told;        // whether download_take has told that it failed
    char *folder;     // chapters: where the pages go until all are there
    FoundPages pages;
    unsigned char *page_states;
    int done, active; // pages; the latter are being loaded
} Item;

static struct {
    char *library; // fixed while threads run

    Mutex lock; // guards everything below
    Condition work;
    bool quit;
    Item *items; // in the order they were asked for
    bool paused; // no chapters for now

    Thread threads[WORKERS]; // started when first needed
    int thread_count;
} d = {.lock = MUTEX_INIT, .work = CONDITION_INIT};

static void free_item(Item *item)
{
    download_free(&item->result);
    found_pages_free(&item->pages);
    free(item->page_states);
    free(item->folder);
    free(item->link);
    free(item);
}

static char *copy_text(const char *text)
{
    size_t size = strlen(text) + 1;
    char *copy = malloc(size);
    return copy ? memcpy(copy, text, size) : NULL;
}

// ---------------------------------------------------------------- Background

static bool should_stop(void *context)
{
    const Item *item = context;
    mutex_lock(&d.lock);
    bool stop = d.quit || item->cancelled;
    mutex_unlock(&d.lock);
    return stop;
}

static char *manga_folder(const Item *item)
{
    return item->result.manga ? fs_join(d.library, item->result.manga) : NULL;
}

static bool has_cover(const char *folder)
{
    FsList list;
    bool found = false;
    if (!fs_list(folder, &list))
        return false;
    for (int i = 0; i < list.count; i++)
        found = found || picture_is_cover(list.entries[i].name);
    fs_list_free(&list);
    return found;
}

static const char *make_folder(Session *session, Item *item)
{
    DownloadResult *r = &item->result;
    const char *error = NULL;
    char *folder = manga_folder(item);
    if (!folder)
        return out_of_memory;
    uint64_t size, modified;
    if (!fs_stat(folder, &size, &modified)) {
        fs_make_dirs(folder);
        r->added = true;
        if (!fs_stat(folder, &size, &modified))
            error = "The library folder cannot be written to";
    }
    if (!error && r->found.cover && !has_cover(folder)) {
        HttpAnswer answer = http_fetch(session->http, r->found.cover, NULL, MAX_PICTURE,
                                       should_stop, item);
        const char *ignored; // it is only a cover
        fetch_save(&answer, folder, "cover", NULL, &ignored);
        free(answer.data);
    }
    free(folder);
    return error;
}

static const char *look_up(Session *session, Item *item)
{
    DownloadResult *r = &item->result;
    const char *error = item->found ? NULL : r->site->find_manga(session, item->link,
                                                                 item->language, &r->found);
    return error || should_stop(item) || !r->manga ? error : make_folder(session, item);
}

// Takes over the pages that were loaded to read them online. Returns whether this one is there.
static bool copy_page(const char *from, const char *to, const char *name)
{
    char *source = fs_join(from, name), *copy = fs_join(to, name);
    size_t size;
    unsigned char *data = source && copy ? fs_read(source, MAX_PICTURE, &size) : NULL;
    bool ok = data && picture_type(data, size) && fs_write(copy, data, size);
    free(data);
    free(source);
    free(copy);
    return ok;
}

// Finds out what the pages are, and which are there from last time.
static const char *start_chapter(Session *session, Item *item)
{
    char *manga = manga_folder(item), name[40];
    snprintf(name, sizeof name, ".%016llx.part", (unsigned long long)fetch_hash(item->link));
    item->folder = manga ? fs_join(manga, name) : NULL;
    free(manga);
    if (!item->folder)
        return out_of_memory;

    const char *error = item->result.site->find_pages(session, item->link, &item->pages);
    if (error)
        return error;
    int count = item->pages.count;
    item->page_states = calloc((size_t)count, 1);
    FetchName *here = calloc((size_t)count, sizeof *here);
    FetchName *read = calloc((size_t)count, sizeof *read);
    char *cache = fetch_cache(item->link);
    if (!item->page_states || !here || !read)
        error = out_of_memory;
    if (!error)
        fs_make_dirs(item->folder);
    if (!error && fetch_find(item->folder, here, count) < 0)
        error = "The library folder cannot be written to";
    if (!error && cache)
        fetch_find(cache, read, count);
    for (int i = 0; !error && i < count && !should_stop(item); i++)
        if (here[i][0] || (read[i][0] && copy_page(cache, item->folder, read[i]))) {
            item->page_states[i] = PAGE_DONE;
            item->done++;
        }
    free(cache);
    free(here);
    free(read);
    return error;
}

static const char *finish_chapter(Item *item)
{
    char *manga = manga_folder(item);
    char *to = manga ? fs_join(manga, item->result.chapter) : NULL;
    const char *error = !to                             ? out_of_memory
                        : !fs_rename(item->folder, to) ? "There already is such a folder"
                                                       : NULL;
    item->result.pages = item->pages.count;
    free(to);
    free(manga);
    return error;
}

// The servers may have changed since we first asked.
static const char *renew_pages(Session *session, Item *item)
{
    FoundPages pages = {0};
    const char *error = item->result.site->find_pages(session, item->link, &pages);
    mutex_lock(&d.lock);
    if (!error && pages.count != item->pages.count)
        error = "The chapter has changed on the site";
    if (!error) {
        FoundPages old = item->pages;
        item->pages = pages;
        pages = old;
    }
    mutex_unlock(&d.lock);
    found_pages_free(&pages);
    return error;
}

static const char *load_page(Session *session, Item *item, int index)
{
    const char *error = NULL;
    for (int attempt = 0; attempt < ATTEMPTS && !should_stop(item); attempt++) {
        if (attempt) {
            session_wait(session, 500 << attempt);
            error = renew_pages(session, item);
            if (error)
                return error;
        }
        mutex_lock(&d.lock);
        char *url = copy_text(item->pages.urls[index]);
        mutex_unlock(&d.lock);
        if (!url)
            return out_of_memory;
        bool ok = fetch_page(session, item->result.site, url, item->folder, index, NULL, &error);
        free(url);
        if (ok)
            return error;
        error = "A page could not be loaded";
    }
    return error;
}

// Finds something to do. For a page, sets `page` to its number.
static Item *next_work(int *page)
{
    bool chapter_busy = false; // the next chapter begins when no page is left to take
    *page = -1;
    for (Item *item = d.paused ? NULL : d.items; item; item = item->next) {
        chapter_busy = chapter_busy || (item->result.chapter && item->state == STARTING);
        if (item->state != LOADING || item->cancelled || item->result.error)
            continue;
        for (int i = 0; i < item->pages.count; i++)
            if (item->page_states[i] == PAGE_TO_DO) {
                *page = i;
                return item;
            }
    }
    for (Item *item = d.items; item; item = item->next)
        if (item->state == WAITING && !(item->result.chapter && (chapter_busy || d.paused)))
            return item;
    return NULL;
}

static void remove_item(Item *item) // with the lock held
{
    Item **link = &d.items;
    while (*link != item)
        link = &(*link)->next;
    *link = item->next;
    free_item(item);
}

// After a thread has done something for this item; with the lock held.
static void check_item(Item *item)
{
    if (item->active || item->state != LOADING)
        return; // others are still at it
    if (item->cancelled) {
        remove_item(item);
    } else if (item->result.error) {
        item->state = FAILED;
    } else if (item->done == item->pages.count) {
        item->state = FINISHING;
        mutex_unlock(&d.lock);
        const char *error = finish_chapter(item);
        mutex_lock(&d.lock);
        item->result.error = error;
        item->state = error ? FAILED : DONE;
    }
}

static void begin(Session *session, Item *item) // with the lock held
{
    bool chapter = item->result.chapter != NULL;
    item->state = STARTING;
    mutex_unlock(&d.lock);
    const char *error = !session->http ? "This system has nothing to download with"
                        : chapter      ? start_chapter(session, item)
                                       : look_up(session, item);
    mutex_lock(&d.lock);
    item->result.error = error;
    if (item->cancelled) {
        remove_item(item);
    } else if (!chapter) {
        item->state = DONE;
    } else if (error) {
        item->state = FAILED;
    } else {
        item->state = LOADING;
        check_item(item); // all pages may be there already
    }
}

static bool is_quitting(void)
{
    mutex_lock(&d.lock);
    bool quit = d.quit;
    mutex_unlock(&d.lock);
    return quit;
}

THREAD_FUNCTION(worker)
{
    (void)arg;
    thread_lower_priority();
    Session session = {.http = http_open(), .stop = should_stop};
    bool idle = false; // there are no reports either
    mutex_lock(&d.lock);
    while (!d.quit) {
        int page;
        Item *item = next_work(&page);
        if (!item) {
            if (idle)
                condition_wait(&d.work, &d.lock);
            mutex_unlock(&d.lock);
            idle = !fetch_report(session.http, is_quitting);
            mutex_lock(&d.lock);
            continue;
        }
        idle = false;
        session.context = item;
        if (page < 0) {
            begin(&session, item);
        } else {
            item->page_states[page] = PAGE_TAKEN;
            item->active++;
            mutex_unlock(&d.lock);
            const char *error = load_page(&session, item, page);
            mutex_lock(&d.lock);
            item->active--;
            if (error && !item->result.error)
                item->result.error = error;
            item->page_states[page] = error ? PAGE_TO_DO : PAGE_DONE;
            item->done += !error;
            // Stopping is not an error, but the page is not there either.
            if (d.quit)
                break;
            check_item(item);
        }
        mutex_unlock(&d.lock);
        condition_wake_all(&d.work);
        plat_wake();
        mutex_lock(&d.lock);
    }
    mutex_unlock(&d.lock);
    http_close(session.http);
    return 0;
}

// ---------------------------------------------------------------- Main thread

void download_start(const char *library_path)
{
    d.library = copy_text(library_path);
}

void download_stop(void)
{
    mutex_lock(&d.lock);
    d.quit = true;
    mutex_unlock(&d.lock);
    condition_wake_all(&d.work);
    for (int i = 0; i < d.thread_count; i++)
        thread_join(d.threads[i]);
    d.thread_count = 0;
    d.quit = false; // the tests start over
    for (Item *item = d.items, *next; item; item = next) {
        next = item->next;
        if (item->state != DONE)
            remove_item(item);
    }
    fetch_forget_reports();
    free(d.library);
    d.library = NULL;
}

void download_pause(bool paused)
{
    mutex_lock(&d.lock);
    bool changed = d.paused != paused;
    d.paused = paused;
    mutex_unlock(&d.lock);
    if (changed)
        condition_wake_all(&d.work);
}

static void add_item(Item *item)
{
    mutex_lock(&d.lock);
    Item **link = &d.items;
    while (*link)
        link = &(*link)->next;
    *link = item;
    mutex_unlock(&d.lock);
    condition_wake_all(&d.work);
    while (d.thread_count < WORKERS && thread_start(&d.threads[d.thread_count], worker, NULL))
        d.thread_count++;
}

bool download_look_up(const char *link, const char *manga, const char *language, bool refresh)
{
    const Extractor *site = extractor_for(link);
    Item *item = site && d.library ? calloc(1, sizeof *item) : NULL;
    if (!item)
        return false;
    item->result.site = site;
    item->result.asked_for_new = !manga;
    item->result.refresh = refresh;
    item->link = copy_text(link);
    item->result.manga = manga ? copy_text(manga) : NULL;
    snprintf(item->language, sizeof item->language, "%s", language);
    if (!item->link || (manga && !item->result.manga)) {
        free_item(item);
        return false;
    }
    add_item(item);
    return true;
}

void download_add(DownloadResult *found, const char *folder)
{
    Item *item = calloc(1, sizeof *item);
    if (item) {
        item->result = *found;
        item->result.manga = copy_text(folder);
        item->found = true;
        item->link = copy_text(found->found.manga.url);
        *found = (DownloadResult){0};
    }
    if (item && item->link && item->result.manga) {
        add_item(item);
        return;
    }
    if (item)
        free_item(item);
    download_free(found);
}

bool download_is_adding(void)
{
    bool adding = false;
    mutex_lock(&d.lock);
    for (const Item *item = d.items; item && !adding; item = item->next)
        adding = item->found;
    mutex_unlock(&d.lock);
    return adding;
}

bool download_is_asking(const char *link)
{
    bool asking = false;
    mutex_lock(&d.lock);
    for (const Item *item = d.items; item && !asking; item = item->next)
        asking = !item->result.chapter && strcmp(item->link, link) == 0;
    mutex_unlock(&d.lock);
    return asking;
}

// Also finds a chapter that is complete but not taken yet. Until then nobody
// else knows, and it must not be loaded once more.
static Item *find(const char *manga, const char *chapter) // with the lock held
{
    for (Item *item = d.items; item; item = item->next)
        if (item->result.chapter && !item->cancelled &&
            strcmp(item->result.chapter, chapter) == 0 && strcmp(item->result.manga, manga) == 0)
            return item;
    return NULL;
}

bool download_chapter(const char *manga, const char *chapter, const char *site, const char *url,
                      int64_t offer)
{
    const Extractor *extractor = extractor_called(site);
    if (!extractor || !d.library)
        return false;
    DownloadState state = download_info(manga, chapter).state;
    if (state == DOWNLOAD_FAILED)
        download_cancel(manga, chapter); // and once more
    else if (state != DOWNLOAD_NONE)
        return true;
    Item *item = calloc(1, sizeof *item);
    if (!item)
        return true;
    item->result.site = extractor;
    item->result.offer = offer;
    item->link = copy_text(url);
    item->result.manga = copy_text(manga);
    item->result.chapter = copy_text(chapter);
    if (item->link && item->result.manga && item->result.chapter)
        add_item(item);
    else
        free_item(item);
    return true;
}

// Is this item about the manga, or if one is given, about its chapter? With the lock held.
// Look-ups for new manga are not, as long as it is not decided where they go.
static bool is_about(const Item *item, const char *manga, const char *chapter)
{
    const DownloadResult *r = &item->result;
    return r->manga && strcmp(r->manga, manga) == 0 &&
           (!chapter || (r->chapter && strcmp(r->chapter, chapter) == 0));
}

static bool is_among(int64_t offer, const int64_t *offers, int count)
{
    int low = 0, high = count;
    while (low < high) {
        int middle = (low + high) / 2;
        if (offers[middle] == offer)
            return true;
        if (offer < offers[middle])
            high = middle;
        else
            low = middle + 1;
    }
    return false;
}

// With `offers`, only what comes from one of these.
static void cancel(const char *manga, const char *chapter, bool look_ups, const int64_t *offers,
                   int count)
{
    mutex_lock(&d.lock);
    for (Item *item = d.items, *next; item; item = next) {
        next = item->next;
        if (item->state == DONE || item->state == FINISHING || !is_about(item, manga, chapter) ||
            (!item->result.chapter && !look_ups) ||
            (offers && !is_among(item->result.offer, offers, count)))
            continue;
        item->cancelled = true;
        if (item->state == WAITING || item->state == FAILED ||
            (item->state == LOADING && !item->active))
            remove_item(item); // no thread knows it
    }
    mutex_unlock(&d.lock);
}

void download_cancel(const char *manga, const char *chapter)
{
    cancel(manga, chapter, false, NULL, 0);
}

void download_cancel_offers(const char *manga, const int64_t *offers, int count)
{
    cancel(manga, NULL, false, offers, count);
}

void download_forget(const char *manga)
{
    cancel(manga, NULL, true, NULL, 0);
}

bool download_is_inside(const char *manga, const char *chapter)
{
    bool inside = false;
    mutex_lock(&d.lock);
    for (const Item *item = d.items; item && !inside; item = item->next)
        inside = item->state != FAILED && is_about(item, manga, chapter);
    mutex_unlock(&d.lock);
    return inside;
}

DownloadInfo download_info(const char *manga, const char *chapter)
{
    DownloadInfo info = {0};
    mutex_lock(&d.lock);
    const Item *item = find(manga, chapter);
    if (item) {
        info.state = item->state == FAILED    ? DOWNLOAD_FAILED
                     : item->state == WAITING ? DOWNLOAD_WAITING
                                              : DOWNLOAD_RUNNING;
        info.error = item->state == FAILED ? item->result.error : NULL;
        if (item->state == LOADING || item->state == FINISHING || item->state == DONE) {
            info.done = item->done;
            info.total = item->pages.count;
        }
    }
    mutex_unlock(&d.lock);
    return info;
}

bool download_busy(const char *manga)
{
    bool busy = false;
    mutex_lock(&d.lock);
    for (const Item *item = d.items; item && !busy; item = item->next)
        busy = item->result.chapter && !item->cancelled && item->state < DONE &&
               strcmp(item->result.manga, manga) == 0;
    mutex_unlock(&d.lock);
    return busy;
}

bool download_take(DownloadResult *result)
{
    bool found = false;
    mutex_lock(&d.lock);
    for (Item *item = d.items; item && !found; item = item->next)
        if (item->state == FAILED && !item->told) {
            const DownloadResult *r = &item->result;
            item->told = true;
            if (error_is_temporary(r->error))
                continue;
            *result = (DownloadResult){.site = r->site, .error = r->error,
                                       .manga = copy_text(r->manga),
                                       .chapter = copy_text(r->chapter), .offer = r->offer};
            found = result->manga && result->chapter;
            if (!found)
                download_free(result);
        } else if (item->state == DONE) {
            *result = item->result;
            memset(&item->result, 0, sizeof item->result); // now theirs
            remove_item(item);
            found = true;
            break;
        }
    mutex_unlock(&d.lock);
    return found;
}

void download_free(DownloadResult *result)
{
    found_manga_free(&result->found);
    free(result->manga);
    free(result->chapter);
    memset(result, 0, sizeof *result);
}
