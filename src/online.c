#include "online.h"
#include "fs.h"
#include "platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { WORKERS = 4, ATTEMPTS = 4, MAX_WANTED = 64 };

uint64_t online_limit = (uint64_t)512 << 20;

// This file in the folder of a chapter has the number of its pages. It is written again
// whenever the chapter is opened, so its date tells when that was.
static const char count_name[] = "count";

typedef struct {
    OnlinePage state;
    bool taken; // a thread is at it
    FetchName file;
    const char *error;
} Page;

static struct {
    Mutex lock; // guards everything below
    Condition work;
    bool quit;
    int chapter; // goes up with each one. Threads give up what they do for an older one

    const Extractor *site;
    char *link, *folder;
    OnlineState state;
    bool taken; // a thread is asking for the pages
    bool trim;  // what is too much in the cache has yet to go
    const char *error;
    Page *pages;
    int count;
    FoundPages found; // where to get them; empty until it is needed
    int serial;       // goes up when that changes
    bool renewing;    // a thread is at that
    int failures;     // counted; and why the last one did
    const char *failure;
    int wanted[MAX_WANTED], wanted_count;

    Thread threads[WORKERS]; // started when first needed
    int thread_count;
} o = {.lock = MUTEX_INIT, .work = CONDITION_INIT};

// What a thread works on. The texts are its own.
typedef struct {
    int chapter, page; // below 0: all of it
    const Extractor *site;
    char *link, *folder;
} Task;

static char *copy_text(const char *text)
{
    size_t size = strlen(text) + 1;
    char *copy = malloc(size);
    return copy ? memcpy(copy, text, size) : NULL;
}

// ---------------------------------------------------------------- Background

static bool is_quitting(void)
{
    mutex_lock(&o.lock);
    bool quit = o.quit;
    mutex_unlock(&o.lock);
    return quit;
}

static bool is_wanted(int page) // with the lock held
{
    bool wanted = false;
    for (int i = 0; i < o.wanted_count && !wanted; i++)
        wanted = o.wanted[i] == page;
    return wanted;
}

static bool is_over(const Task *task) // with the lock held
{
    return o.quit || o.chapter != task->chapter || (task->page >= 0 && !is_wanted(task->page));
}

static bool should_stop(void *context)
{
    mutex_lock(&o.lock);
    bool stop = is_over(context);
    mutex_unlock(&o.lock);
    return stop;
}

static int read_count(const char *folder)
{
    char *path = fs_join(folder, count_name);
    size_t size;
    unsigned char *text = path ? fs_read(path, 16, &size) : NULL;
    int count = 0;
    for (size_t i = 0; text && i < size && text[i] >= '0' && text[i] <= '9' && count < 100000; i++)
        count = count * 10 + text[i] - '0';
    free(text);
    free(path);
    return count;
}

static void write_count(const char *folder, int count)
{
    char text[16], *path = fs_join(folder, count_name);
    int length = snprintf(text, sizeof text, "%d", count);
    if (path)
        fs_write(path, text, (size_t)length);
    free(path);
}

// Finds out how many pages there are. From last time, if it was open before: then the site is
// only asked once a page is missing.
static void list_pages(Session *session, const Task *task)
{
    FoundPages found = {0};
    const char *error = NULL;
    int count = read_count(task->folder);
    if (!count) {
        error = !session->http ? "This system has nothing to read online with"
                               : task->site->find_pages(session, task->link, &found);
        count = error ? 0 : found.count;
    }
    Page *pages = calloc((size_t)count + 1, sizeof *pages);
    FetchName *files = calloc((size_t)count + 1, sizeof *files);
    if (!error && (!pages || !files))
        error = out_of_memory;
    if (!error) {
        fs_make_dirs(task->folder);
        if (fetch_find(task->folder, files, count) < 0)
            error = "There is no folder to keep the pages in";
        else
            write_count(task->folder, count);
    }
    for (int i = 0; !error && i < count; i++) {
        memcpy(pages[i].file, files[i], sizeof *files);
        pages[i].state = files[i][0] ? ONLINE_HERE : ONLINE_WAITING;
    }
    free(files);

    mutex_lock(&o.lock);
    if (o.chapter == task->chapter) {
        o.taken = false;
        o.state = error ? ONLINE_FAILED : ONLINE_LISTED;
        o.error = error;
        if (!error) {
            o.pages = pages;
            o.count = count;
            o.found = found;
            o.trim = true;
            pages = NULL;
            found = (FoundPages){0};
        }
    }
    mutex_unlock(&o.lock);
    free(pages);
    found_pages_free(&found);
}

// Asks for the addresses of the pages. They are not good for long, so that may be necessary
// more than once. `serial` tells which ones did not work. Several threads notice that at the
// same time, but only one of them asks, for all of them.
static const char *renew(Session *session, const Task *task, int serial)
{
    mutex_lock(&o.lock);
    int failures = o.failures;
    while (o.renewing && !is_over(task))
        condition_wait(&o.work, &o.lock);
    const char *failure = o.failures != failures ? o.failure : NULL;
    bool mine = !is_over(task) && o.serial == serial && !failure;
    o.renewing = o.renewing || mine;
    mutex_unlock(&o.lock);
    if (!mine)
        return failure;

    // The others wait for the answer, so it does not matter if this page is still wanted.
    Task all = *task;
    all.page = -1;
    Session asking = {session->http, should_stop, &all};
    FoundPages found = {0};
    const char *error = task->site->find_pages(&asking, task->link, &found);
    mutex_lock(&o.lock);
    bool current = o.chapter == task->chapter;
    bool changed = current && !error && found.count != o.count;
    if (changed)
        error = "The chapter has changed on the site. Open it once more";
    if (current && !error) {
        FoundPages old = o.found;
        o.found = found;
        found = old;
        o.serial++;
    }
    if (current && error) {
        o.failures++;
        o.failure = error;
    }
    if (current)
        o.renewing = false;
    mutex_unlock(&o.lock);
    condition_wake_all(&o.work);
    found_pages_free(&found);
    if (changed)
        fs_remove_folder(task->folder); // so that the next time, all of it is new
    return error;
}

static void load_page(Session *session, const Task *task)
{
    const char *error = NULL;
    FetchName file = "";
    bool ok = false;
    for (int attempt = 0; attempt < ATTEMPTS && !ok && !should_stop(session->context); attempt++) {
        if (attempt > 1)
            session_wait(session, 250 << attempt);
        mutex_lock(&o.lock);
        bool current = o.chapter == task->chapter;
        int serial = o.serial;
        char *url = current && task->page < o.found.count ? copy_text(o.found.urls[task->page])
                                                          : NULL;
        mutex_unlock(&o.lock);
        if (url) {
            error = NULL;
            ok = fetch_page(session, task->site, url, task->folder, task->page, file, &error);
            free(url);
            if (ok)
                break;
        }
        error = renew(session, task, serial);
        if (error)
            break;
        attempt -= !url && attempt == 0; // that was not one yet
        error = "The page could not be loaded";
    }
    mutex_lock(&o.lock);
    if (o.chapter == task->chapter) {
        Page *page = &o.pages[task->page];
        page->taken = false;
        if (ok && !error) {
            page->state = ONLINE_HERE;
            memcpy(page->file, file, sizeof file);
        } else if (!is_over(task)) {
            page->state = ONLINE_BROKEN;
            page->error = error;
        }
    }
    mutex_unlock(&o.lock);
}

typedef struct {
    char *path;
    uint64_t size, opened;
} Kept;

static int compare_kept(const void *left, const void *right)
{
    const Kept *x = left, *y = right;
    return (x->opened > y->opened) - (x->opened < y->opened);
}

static Kept look_at(char *path)
{
    Kept kept = {.path = path};
    FsList files;
    if (!fs_list(path, &files))
        return kept;
    for (int i = 0; i < files.count; i++) {
        char *file = fs_join(path, files.entries[i].name);
        uint64_t size, modified;
        if (file && fs_stat(file, &size, &modified)) {
            kept.size += size;
            if (strcmp(files.entries[i].name, count_name) == 0)
                kept.opened = modified;
        }
        free(file);
    }
    fs_list_free(&files);
    return kept;
}

// Removes the chapters that were opened the longest time ago, as many as it takes.
static void trim_cache(const char *current)
{
    char *cache = fs_cache_dir(), *folder = cache ? fs_join(cache, "pages") : NULL;
    FsList list = {0};
    Kept *kept = folder && fs_list(folder, &list) ? calloc((size_t)list.count + 1, sizeof *kept)
                                                  : NULL;
    int count = 0;
    uint64_t all = 0;
    for (int i = 0; kept && i < list.count && !is_quitting(); i++) {
        char *path = fs_join(folder, list.entries[i].name);
        if (!path)
            continue;
        kept[count] = look_at(path);
        all += kept[count++].size;
    }
    if (count)
        qsort(kept, (size_t)count, sizeof *kept, compare_kept);
    for (int i = 0; i < count; i++) {
        if (all > online_limit && strcmp(kept[i].path, current) != 0 && !is_quitting()) {
            fs_remove_folder(kept[i].path);
            all -= kept[i].size;
        }
        free(kept[i].path);
    }
    free(kept);
    fs_list_free(&list);
    free(folder);
    free(cache);
}

// Finds something to do for this chapter, with the lock held. `page` is below 0 if it is about
// all of them.
static bool next_work(int *page)
{
    *page = -1;
    if (o.state == ONLINE_ASKING && !o.taken) {
        o.taken = true;
        return true;
    }
    for (int i = 0; o.state == ONLINE_LISTED && i < o.wanted_count; i++) {
        Page *wanted = &o.pages[o.wanted[i]];
        if (wanted->state == ONLINE_WAITING && !wanted->taken) {
            wanted->taken = true;
            *page = o.wanted[i];
            return true;
        }
    }
    return false;
}

static void work_on(Session *session, int page) // with the lock held
{
    Task task = {o.chapter, page, o.site, copy_text(o.link), copy_text(o.folder)};
    if (!task.link || !task.folder) {
        o.state = ONLINE_FAILED;
        o.error = out_of_memory;
        o.taken = false;
    }
    mutex_unlock(&o.lock);
    session->context = &task;
    if (task.link && task.folder) {
        if (page < 0)
            list_pages(session, &task);
        else
            load_page(session, &task);
    }
    free(task.link);
    free(task.folder);
    condition_wake_all(&o.work);
    plat_wake();
    mutex_lock(&o.lock);
}

THREAD_FUNCTION(worker)
{
    (void)arg;
    Session session = {.http = http_open(), .stop = should_stop};
    bool idle = false; // there are no reports either
    mutex_lock(&o.lock);
    while (!o.quit) {
        int page;
        if (next_work(&page)) {
            idle = false;
            work_on(&session, page);
            continue;
        }
        if (idle)
            condition_wait(&o.work, &o.lock);
        char *current = o.trim && o.state == ONLINE_LISTED ? copy_text(o.folder) : NULL;
        o.trim = o.trim && !current;
        mutex_unlock(&o.lock);
        if (current)
            trim_cache(current);
        free(current);
        idle = !session.http || !fetch_report(session.http, is_quitting);
        mutex_lock(&o.lock);
    }
    mutex_unlock(&o.lock);
    http_close(session.http);
    return 0;
}

// ---------------------------------------------------------------- Main thread

bool online_knows(const char *site)
{
    return extractor_called(site) != NULL;
}

// Forgets the chapter, with the lock held. Threads that are busy with it notice soon.
static void forget(void)
{
    o.chapter++;
    o.state = ONLINE_CLOSED;
    o.taken = o.trim = o.renewing = false;
    o.error = NULL;
    o.wanted_count = o.count = 0;
    found_pages_free(&o.found);
    free(o.pages);
    free(o.link);
    free(o.folder);
    o.pages = NULL;
    o.link = o.folder = NULL;
}

void online_open(const char *site, const char *link)
{
    char *folder = fetch_cache(link), *copy = copy_text(link);
    mutex_lock(&o.lock);
    forget();
    o.site = extractor_called(site);
    o.link = copy;
    o.folder = folder;
    bool ok = o.site && copy && folder;
    o.state = ok ? ONLINE_ASKING : ONLINE_FAILED;
    o.error = ok ? NULL : !o.site ? "Chapters cannot be read from this site"
                                  : "There is no folder to keep the pages in";
    mutex_unlock(&o.lock);
    condition_wake_all(&o.work);
    while (ok && o.thread_count < WORKERS &&
           thread_start(&o.threads[o.thread_count], worker, NULL))
        o.thread_count++;
}

void online_close(void)
{
    mutex_lock(&o.lock);
    forget();
    mutex_unlock(&o.lock);
    condition_wake_all(&o.work);
}

void online_stop(void)
{
    mutex_lock(&o.lock);
    forget();
    o.quit = true;
    mutex_unlock(&o.lock);
    condition_wake_all(&o.work);
    for (int i = 0; i < o.thread_count; i++)
        thread_join(o.threads[i]);
    o.thread_count = 0;
    o.quit = false; // the tests start over
}

OnlineState online_state(int *count, const char **error)
{
    mutex_lock(&o.lock);
    OnlineState state = o.state;
    *count = o.count;
    *error = o.error;
    mutex_unlock(&o.lock);
    return state;
}

void online_want(const int *pages, int count)
{
    bool news = false;
    mutex_lock(&o.lock);
    int kept = 0;
    for (int i = 0; i < count && kept < MAX_WANTED && o.state == ONLINE_LISTED; i++) {
        if (pages[i] < 0 || pages[i] >= o.count || o.pages[pages[i]].state != ONLINE_WAITING)
            continue;
        news = news || kept >= o.wanted_count || o.wanted[kept] != pages[i];
        o.wanted[kept++] = pages[i];
    }
    o.wanted_count = kept;
    mutex_unlock(&o.lock);
    if (news)
        condition_wake_all(&o.work);
}

OnlinePage online_page(int page, FetchName file, const char **error)
{
    OnlinePage state = ONLINE_WAITING;
    *error = NULL;
    mutex_lock(&o.lock);
    if (o.state == ONLINE_FAILED) {
        state = ONLINE_BROKEN;
        *error = o.error;
    } else if (page >= 0 && page < o.count) {
        state = o.pages[page].state;
        *error = o.pages[page].error;
        memcpy(file, o.pages[page].file, sizeof(FetchName));
    }
    mutex_unlock(&o.lock);
    return state;
}

const char *online_folder(void)
{
    return o.folder; // only this thread changes it
}

void online_again(int page)
{
    mutex_lock(&o.lock);
    if (page >= 0 && page < o.count && !o.pages[page].taken)
        o.pages[page] = (Page){.state = ONLINE_WAITING};
    mutex_unlock(&o.lock);
    condition_wake_all(&o.work);
}

bool online_is_busy(void)
{
    mutex_lock(&o.lock);
    bool busy = o.state == ONLINE_ASKING;
    for (int i = 0; i < o.wanted_count && !busy; i++)
        busy = o.pages[o.wanted[i]].state == ONLINE_WAITING;
    mutex_unlock(&o.lock);
    return busy;
}
