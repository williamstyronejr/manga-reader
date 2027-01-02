#include "book.h"
#include "chapter.h"
#include "fs.h"
#include "library.h"
#include "online.h"
#include "picture.h"
#include "platform.h"
#include "settings.h"
#include "thread.h"

#include <stdlib.h>
#include <string.h>

// Two, so that the next page can load while a slow one is still being decoded.
enum { WORKERS = 2, MAX_QUEUE = 64 };
// Larger pages are halved. Few screens can show more, and memory is limited.
enum { MAX_WIDTH = 4096, MAX_AREA = 16 << 20 };
// Bytes for the pages in memory, on the GPU or not. Enough for usual pages; tall strips
// can take 200 MB each. See book_want for what is loaded even if it is too much. The user
// can switch this off.
#define MAX_MEMORY ((size_t)256 << 20)
// Pages that are loaded from a website ahead of the one on screen. They only take space on the
// disk before it is their turn.
enum { AHEAD = 6 };

typedef enum { LIST_CHAPTERS, LIST_PAGES, LOAD_PAGE, COUNT_PAGES } JobKind;

// First a request, then, filled in by a worker, its answer.
typedef struct Job {
    struct Job *next;
    JobKind kind;
    int generation;
    int index; // page or chapter
    char *path; // of the manga or the chapter
    bool archive; // that chapter is a ZIP file
    char *name; // of the page

    FsList list;
    int pages; // -1: these are chapters, not pages
    Page page;
} Job;

static struct {
    Book view;  // main thread only
    char *path; // main thread only
    bool folders_listed;   // main thread only; the chapters on disk are in the view
    bool reloading;        // main thread only; the database has been asked again
    bool outdated;         // main thread only; the list has to be put together again
    bool by_volume;        // main thread only; for sorting
    const Offer **offers;  // main thread only; the chapters point into this
    int keep_first, keep_last; // pages; main thread only
    bool asked;            // main thread only; a website, about the chapter being read
    int pages_serial;      // main thread only; see book_pages_serial

    Mutex lock; // guards everything below
    Condition work;
    bool quit;
    int generation;  // goes up when another manga or chapter is opened...
    Job *urgent;     // ...which replaces this
    Job *queue[MAX_QUEUE]; // pages, most wanted first
    int queued;
    int book;        // goes up when another manga is opened
    Job *count, *count_last; // chapters whose pages are to be counted
    int counting;    // threads that do so now
    bool reading;    // a chapter is open
    Job *results;

    Thread threads[WORKERS]; // started when first needed
    int thread_count;
} b = {.view = {.reading = -1}, .lock = MUTEX_INIT, .work = CONDITION_INIT};

static void free_page(Page *page)
{
    for (int i = 0; i < page->part_count; i++)
        image_free(&page->parts[i]);
    free(page->parts);
    page->parts = NULL;
    page->part_count = 0;
    page->state = PAGE_UNLOADED;
}

static void free_job(Job *job)
{
    if (!job)
        return;
    // Not free_page: workers call this too, and pages here never saw the GPU.
    for (int i = 0; i < job->page.part_count; i++)
        free(job->page.parts[i].pixels);
    free(job->page.parts);
    fs_list_free(&job->list);
    free(job->path);
    free(job->name);
    free(job);
}

static void free_jobs(Job *job)
{
    while (job) {
        Job *next = job->next;
        free_job(job);
        job = next;
    }
}

// ---------------------------------------------------------------- Background

static void list_chapters(Job *job)
{
    job->pages = -1;
    if (!fs_list(job->path, &job->list))
        return;
    bool chapters = false;
    for (int i = 0; i < job->list.count; i++)
        chapters = chapters || chapter_is_here(&job->list.entries[i]);
    if (chapters) {
        chapter_keep(&job->list);
        return;
    }
    chapter_keep_pages(&job->list);
    // A cover is not something to read.
    job->pages = job->list.count == 1 && picture_is_cover(job->list.entries[0].name)
                     ? 0 : job->list.count;
}

static bool is_too_large(int w, int h)
{
    return h > 1 && (w > MAX_WIDTH || (w >= 2048 && w > MAX_AREA / h));
}

static void load_page(const Job *job, Page *page)
{
    page->state = PAGE_BROKEN;
    Picture picture;
    if (!chapter_load_page(job->path, job->archive, job->name,
                           (PictureWish){is_too_large, PART_ROWS}, &picture))
        return;
    page->parts = calloc((size_t)picture.part_count, sizeof *page->parts);
    if (!page->parts) {
        picture_free(&picture);
        return;
    }
    page->width = picture.width;
    page->height = picture.height;
    page->state = PAGE_LOADED;
    for (int i = 0; i < picture.part_count; i++) {
        int below = picture.height - i * PART_ROWS;
        page->parts[page->part_count++] = (Image){
            .width = picture.width, .height = below < PART_ROWS ? below : PART_ROWS,
            .pixels = picture.parts[i]}; // now ours
    }
    free(picture.parts);
}

static Job *next_job(void) // with the lock held
{
    Job *job = b.urgent;
    if (job) {
        b.urgent = NULL;
    } else if (b.queued) {
        job = b.queue[0];
        memmove(b.queue, b.queue + 1, (size_t)--b.queued * sizeof *b.queue);
    } else if (b.count && !(b.reading && b.counting)) { // a thread stays free for pages
        job = b.count;
        b.count = job->next;
        job->next = NULL;
        b.counting++;
    }
    return job;
}

THREAD_FUNCTION(worker)
{
    (void)arg;
    mutex_lock(&b.lock);
    while (!b.quit) {
        Job *job = next_job();
        if (!job) {
            condition_wait(&b.work, &b.lock);
            continue;
        }
        mutex_unlock(&b.lock);

        switch (job->kind) {
        case LIST_CHAPTERS:
            list_chapters(job);
            break;
        case LIST_PAGES:
        case COUNT_PAGES:
            chapter_list_pages(job->path, job->archive, &job->list);
            job->pages = job->list.count;
            break;
        case LOAD_PAGE:
            load_page(job, &job->page);
            break;
        }

        mutex_lock(&b.lock);
        b.counting -= job->kind == COUNT_PAGES;
        job->next = b.results;
        b.results = job;
        mutex_unlock(&b.lock);
        plat_wake();
        mutex_lock(&b.lock);
    }
    mutex_unlock(&b.lock);
    return 0;
}

// ---------------------------------------------------------------- Main thread

static Job *new_job(JobKind kind, int index, char *path)
{
    Job *job = path ? calloc(1, sizeof *job) : NULL;
    if (!job) {
        free(path);
        return NULL;
    }
    job->kind = kind;
    job->index = index;
    job->path = path;
    return job;
}

static void cut_queue(int length) // with the lock held
{
    while (b.queued > length) {
        Job *job = b.queue[--b.queued];
        b.view.pages[job->index].state = PAGE_UNLOADED;
        free_job(job);
    }
}

static void start_workers(void)
{
    while (b.thread_count < WORKERS && thread_start(&b.threads[b.thread_count], worker, NULL))
        b.thread_count++;
}

// Makes everything asked for so far obsolete, except for counting. `reading` tells whether
// a chapter is open from now on.
static void request(Job *job, bool reading)
{
    mutex_lock(&b.lock);
    cut_queue(0);
    free_job(b.urgent);
    b.urgent = job;
    b.reading = reading;
    b.generation++;
    if (job)
        job->generation = b.generation;
    mutex_unlock(&b.lock);
    condition_wake_all(&b.work);
    if (job)
        start_workers();
}

static void free_pages(void)
{
    b.pages_serial += b.view.page_count > 0;
    for (int i = 0; i < b.view.page_count; i++) {
        free_page(&b.view.pages[i]);
        free(b.view.pages[i].name);
    }
    free(b.view.pages);
    b.view.pages = NULL;
    b.view.page_count = 0;
    b.view.pages_listed = false;
}

static void stop_reading(void)
{
    free_pages();
    online_close();
    b.asked = b.view.damaged = false;
    b.view.online = NULL;
    b.view.error = NULL;
    b.view.reading = -1;
}

static void free_chapter(Chapter *chapter)
{
    free(chapter->name);
    free(chapter->title);
    free(chapter->path);
}

void book_close(void)
{
    request(NULL, false);
    mutex_lock(&b.lock);
    free_jobs(b.count);
    b.count = b.count_last = NULL;
    b.book++;
    mutex_unlock(&b.lock);

    stop_reading();
    for (int i = 0; i < b.view.chapter_count; i++)
        free_chapter(&b.view.chapters[i]);
    free(b.view.chapters);
    store_free(&b.view.stored);
    free(b.view.title);
    free(b.offers);
    free(b.path);
    b.view = (Book){.reading = -1};
    b.offers = NULL;
    b.path = NULL;
    b.folders_listed = b.reloading = b.outdated = false;
}

static char *copy_text(const char *text)
{
    size_t size = strlen(text) + 1;
    char *copy = malloc(size);
    return copy ? memcpy(copy, text, size) : NULL;
}

void book_open(const char *library_path, const char *title)
{
    char *path = fs_join(library_path, title), *copy = copy_text(title);
    book_close(); // only now, because the title may belong to the old book
    b.path = path;
    b.view.title = copy;
    if (path && copy)
        request(new_job(LIST_CHAPTERS, 0, copy_text(path)), false);
    if (copy)
        store_load(copy);
}

// Where the chapter can be read online: the offer that it is from or would be taken from, or
// else the best one. But not `except`, which has been tried. NULL if there is none.
static const Offer *find_online(const Book *book, const Chapter *chapter, const Offer *except)
{
    for (int i = -1; i < chapter->offer_count; i++) {
        const Offer *offer = i < 0 ? chapter->offer : chapter->offers[i];
        if (offer && offer != except && online_knows(book->stored.sources[offer->source].site))
            return offer;
    }
    return NULL;
}

bool book_can_read(const Book *book, int index)
{
    if (index < 0 || index >= book->chapter_count)
        return false;
    const Chapter *chapter = &book->chapters[index];
    return (chapter->path && chapter->pages != 0) || find_online(book, chapter, NULL);
}

// Asks a website for the chapter that is open. Returns false if there is none to ask.
static bool read_online(const Offer *except)
{
    const Offer *offer = find_online(&b.view, &b.view.chapters[b.view.reading], except);
    if (!offer)
        return false;
    b.view.online = offer;
    b.asked = true;
    online_open(b.view.stored.sources[offer->source].site, offer->url);
    start_workers();
    return true;
}

void book_read(int index)
{
    const Chapter *chapter = index >= 0 && index < b.view.chapter_count ? &b.view.chapters[index]
                                                                        : NULL;
    bool open = chapter && (chapter->path || book_can_read(&b.view, index));
    request(NULL, open);
    stop_reading();
    if (!open)
        return;
    b.view.reading = index;
    if (!chapter->path) {
        read_online(NULL);
        return;
    }
    Job *job = new_job(LIST_PAGES, index, copy_text(chapter->path));
    if (job)
        job->archive = chapter->archive;
    request(job, true);
}

void book_retry(void)
{
    int count;
    const char *error;
    if (!b.view.online || b.asked)
        return;
    bool all = online_state(&count, &error) == ONLINE_FAILED;
    for (int i = 0; i < b.view.page_count; i++) {
        Page *page = &b.view.pages[i];
        if (!page->online || page->state != PAGE_BROKEN)
            continue;
        page->state = PAGE_UNLOADED;
        page->error = NULL;
        page->again = false;
        if (!all)
            online_again(i);
    }
    if (!all)
        return;
    if (!b.view.page_count)
        b.view.pages_listed = false;
    b.view.error = NULL;
    read_online(NULL);
}

void book_stop(void)
{
    book_close();
    mutex_lock(&b.lock);
    b.quit = true;
    mutex_unlock(&b.lock);
    condition_wake_all(&b.work);
    for (int i = 0; i < b.thread_count; i++)
        thread_join(b.threads[i]);
    online_stop();
    b.thread_count = 0;
    b.quit = false; // the tests start over
    free_jobs(b.results);
    b.results = NULL;
}

static void take_chapters(Job *job)
{
    // Pages directly in the folder are a chapter of their own.
    int count = job->pages < 0 ? job->list.count : job->pages > 0;
    b.folders_listed = true;
    b.view.chapters = count ? calloc((size_t)count, sizeof *b.view.chapters) : NULL;
    for (int i = 0; b.view.chapters && i < count; i++) {
        Chapter chapter = {.pages = job->pages, .number = -1, .volume = -1};
        if (job->pages < 0) {
            chapter.name = copy_text(job->list.entries[i].name);
            chapter.path = fs_join(b.path, job->list.entries[i].name);
            chapter.archive = !job->list.entries[i].is_dir;
            chapter.number = chapter_number(job->list.entries[i].name);
            chapter.volume = chapter_volume(job->list.entries[i].name);
        } else {
            chapter.name = copy_text("");
            chapter.path = copy_text(b.path);
        }
        chapter.title = copy_text(""); // the real one follows once more is known
        if (!chapter.name || !chapter.path || !chapter.title) {
            free_chapter(&chapter);
            break;
        }
        b.view.chapters[b.view.chapter_count++] = chapter;
    }
    if (job->pages >= 0)
        return;

    mutex_lock(&b.lock);
    for (int i = 0; i < b.view.chapter_count; i++) {
        Job *count_job = new_job(COUNT_PAGES, i, copy_text(b.view.chapters[i].path));
        if (!count_job)
            break;
        count_job->generation = b.book;
        count_job->archive = b.view.chapters[i].archive;
        if (b.count)
            b.count_last->next = count_job;
        else
            b.count = count_job;
        b.count_last = count_job;
    }
    mutex_unlock(&b.lock);
    condition_wake_all(&b.work);
}

static void take_pages(Job *job)
{
    int count = job->list.count;
    b.view.chapters[b.view.reading].pages = count;
    if (!count && read_online(NULL)) {
        b.view.damaged = true;
        return;
    }
    b.view.pages_listed = true;
    b.view.pages = count ? calloc((size_t)count, sizeof *b.view.pages) : NULL;
    for (int i = 0; b.view.pages && i < count; i++) {
        b.view.pages[b.view.page_count++].name = job->list.entries[i].name;
        job->list.entries[i].name = NULL; // now ours
    }
}

static bool worth_keeping(int page)
{
    return page >= b.keep_first && page <= b.keep_last;
}

// This page could not be read from where it should be. Returns whether there is another way.
static bool rescue(Page *page, int index)
{
    if (page->online) { // the file is damaged, or somebody has emptied the cache
        page->error = page->again ? "The picture is damaged" : NULL;
        if (page->again)
            return false;
        page->again = true;
        online_again(index);
        return true;
    }
    if (!b.view.online && !read_online(NULL))
        return false;
    b.view.damaged = true;
    page->online = true; // see follow_online
    return true;
}

static void take_page(Job *job)
{
    Page *page = &b.view.pages[job->index];
    page->state = PAGE_UNLOADED;
    if (!worth_keeping(job->index)) {
        page->width = job->page.width;
        page->height = job->page.height;
        return;
    }
    if (job->page.state == PAGE_BROKEN && rescue(page, job->index))
        return;
    job->page.name = page->name;
    job->page.online = page->online;
    job->page.error = page->error;
    *page = job->page;
    job->page = (Page){0}; // now ours
}

// From now on all pages are from the website.
static void use_online(int count)
{
    request(NULL, true); // what is on its way from the disk
    free_pages();
    b.view.pages_listed = true;
    b.view.pages = calloc((size_t)count, sizeof *b.view.pages);
    for (int i = 0; b.view.pages && i < count; i++)
        b.view.pages[b.view.page_count++] = (Page){.name = copy_text(""), .online = true};
    Chapter *chapter = &b.view.chapters[b.view.reading];
    if (!chapter->path)
        chapter->pages = count;
}

// Takes in what a website has answered about the chapter that is open.
static void follow_online(void)
{
    int count;
    const char *error;
    OnlineState state = b.asked ? online_state(&count, &error) : ONLINE_ASKING;
    if (state == ONLINE_ASKING)
        return;
    b.asked = false;
    const Chapter *chapter = &b.view.chapters[b.view.reading];
    bool from_there = chapter->offer == b.view.online; // the pages on disk are
    if (state == ONLINE_LISTED) {
        // Single pages can only be replaced if the others are from there too. The pages of
        // another team may be others, or in another place.
        if (!from_there || count != b.view.page_count)
            use_online(count);
        return;
    }
    if (chapter->path && from_there && !error_is_temporary(error) && read_online(b.view.online))
        return;
    if (!b.view.page_count) {
        b.view.error = error;
        b.view.pages_listed = true;
    }
}

// Chapters without a number come last.
static int compare_chapters(const void *left, const void *right)
{
    const Chapter *x = left, *y = right;
    if ((x->number < 0) != (y->number < 0))
        return x->number < 0 ? 1 : -1;
    if (b.by_volume && x->number >= 0 && x->volume != y->volume)
        return x->volume < 0 ? 1 : y->volume < 0 ? -1 : x->volume < y->volume ? -1 : 1;
    if (x->number != y->number && x->number >= 0)
        return x->number < y->number ? -1 : 1;
    return fs_natural_compare(x->name, y->name);
}

// The chapter that these offers are for, added if need be.
static Chapter *chapter_of(const Offer *offer)
{
    char *name = offer_folder(offer);
    if (!name)
        return NULL;
    for (int i = 0; i < b.view.chapter_count; i++) {
        Chapter *chapter = &b.view.chapters[i];
        bool same_volume = offer->volume < 0 || chapter->volume == offer->volume;
        char *plain = offer->number < 0 ? chapter_plain_name(chapter->name, chapter->archive)
                                        : NULL;
        bool same = offer->number >= 0 ? chapter->number == offer->number && same_volume
                                       : plain && fs_natural_compare(plain, name) == 0;
        free(plain);
        if (same) {
            free(name);
            return chapter;
        }
    }
    char *title = copy_text("");
    Chapter *grown = realloc(b.view.chapters,
                             ((size_t)b.view.chapter_count + 1) * sizeof *grown);
    if (grown)
        b.view.chapters = grown;
    if (!grown || !title) {
        free(title);
        free(name);
        return NULL;
    }
    grown += b.view.chapter_count++;
    *grown = (Chapter){.name = name, .title = title, .number = offer->number,
                       .volume = offer->volume, .pages = 0};
    return grown;
}

// Puts together what is on disk and what the sources have. Called again after
// every choice of the user.
static void combine(void)
{
    b.outdated = false;
    Book *book = &b.view;
    int kept = 0;
    for (int i = 0; i < book->chapter_count; i++) {
        Chapter chapter = book->chapters[i];
        chapter.offer_count = 0;
        if (chapter.path)
            book->chapters[kept++] = chapter;
        else
            free_chapter(&chapter);
    }
    book->chapter_count = kept;

    const StoredManga *stored = &book->stored;
    book->language = stored->language[0] ? stored->language : settings_get()->language;
    book->source = stored->source_count ? 0 : -1;
    for (int i = 0; i < stored->source_count; i++)
        if (stored->sources[i].id == stored->source)
            book->source = i;
    if (!b.offers && stored->offer_count)
        b.offers = malloc((size_t)stored->offer_count * sizeof *b.offers);
    int offers = b.offers ? offer_sort(stored->offers, stored->offer_count, book->language,
                                       book->source, b.offers) : 0;
    b.by_volume = false;
    for (int i = 0; i < offers; i++)
        b.by_volume = b.by_volume || (b.offers[i]->number >= 0 && b.offers[i]->volume >= 0);
    for (int i = 0, end; i < offers; i = end) {
        for (end = i + 1; end < offers && offer_same_chapter(b.offers[i], b.offers[end]); end++) {
        }
        Chapter *chapter = chapter_of(b.offers[i]);
        if (chapter && !chapter->offer_count) {
            chapter->offers = &b.offers[i];
            chapter->offer_count = end - i;
        }
    }
    // Without sources, the order of the folders is good enough.
    if (stored->source_count && book->chapter_count)
        qsort(book->chapters, (size_t)book->chapter_count, sizeof *book->chapters,
              compare_chapters);

    for (int i = 0; i < book->chapter_count; i++) {
        Chapter *chapter = &book->chapters[i];
        const StoredChapter *known = store_find_chapter(stored, chapter->name);
        chapter->progress = known ? known->progress : (Progress){0};
        if (chapter->path) {
            chapter->offer = known ? store_offer(stored, known->origin) : NULL;
        } else {
            chapter->pages = known ? known->pages : 0;
            chapter->offer = chapter->offers[0];
            for (int k = 0; known && k < chapter->offer_count; k++)
                if (chapter->offers[k]->id == known->choice)
                    chapter->offer = chapter->offers[k];
        }
        // Some sites have no titles, but maybe another one does.
        const Offer *titled = chapter->offer;
        for (int k = 0; titled && !titled->title[0] && k < chapter->offer_count; k++)
            if (chapter->offers[k]->title[0])
                titled = chapter->offers[k];
        char *title = titled             ? offer_title(titled)
                      : chapter->name[0] ? chapter_plain_name(chapter->name, chapter->archive)
                                         : copy_text(library_name(book->title));
        if (title) {
            free(chapter->title);
            chapter->title = title;
        }
    }
}

// Takes in the number of pages. The chapter may have moved since it was asked for.
static void take_count(const Job *job)
{
    for (int i = 0; i < b.view.chapter_count; i++) {
        Chapter *chapter = &b.view.chapters[(job->index + i) % b.view.chapter_count];
        if (chapter->path && strcmp(chapter->path, job->path) == 0) {
            chapter->pages = job->pages;
            return;
        }
    }
}

Book *book_update(void)
{
    mutex_lock(&b.lock);
    Job *results = b.results;
    b.results = NULL;
    mutex_unlock(&b.lock);

    while (results) {
        Job *job = results;
        results = job->next;
        // Only this thread changes the generations, so it can look without the lock.
        bool current = job->generation == (job->kind == COUNT_PAGES ? b.book : b.generation);
        if (current && job->kind == LIST_CHAPTERS)
            take_chapters(job);
        else if (current && job->kind == LIST_PAGES)
            take_pages(job);
        else if (current && job->kind == LOAD_PAGE)
            take_page(job);
        else if (current)
            take_count(job);
        free_job(job);
    }
    follow_online();

    // Not shown before both are there: the list would change under the pointer.
    if (b.folders_listed && !b.view.listed && store_take(&b.view.stored)) {
        combine();
        b.view.listed = true;
    } else if (b.reloading && b.view.listed && b.view.reading < 0) {
        StoredManga stored;
        if (store_take(&stored)) {
            // The chapters point into what is about to go.
            store_free(&b.view.stored);
            free(b.offers);
            b.offers = NULL;
            b.view.stored = stored;
            b.reloading = false;
            combine();
        }
    }
    if (b.outdated && b.view.listed && b.view.reading < 0)
        combine();
    return &b.view;
}

int book_pages_serial(void)
{
    return b.pages_serial;
}

static void set_progress(Chapter *chapter, Progress progress)
{
    chapter->progress = progress;
    StoredChapter *known = store_chapter(&b.view.stored, chapter->name);
    if (known)
        known->progress = progress;
}

void book_save(Progress progress, int64_t session)
{
    if (b.view.reading < 0)
        return;
    Chapter *chapter = &b.view.chapters[b.view.reading];
    set_progress(chapter, progress);
    StoredChapter *known = store_chapter(&b.view.stored, chapter->name);
    if (known)
        known->pages = b.view.page_count;
    store_save(b.view.title, chapter->name, progress, b.view.page_count, session);
}

void book_mark(int index, bool read)
{
    if (index < 0 || index >= b.view.chapter_count || !b.view.listed)
        return;
    Chapter *chapter = &b.view.chapters[index];
    set_progress(chapter,
                 (Progress){.read = read, .last_read = chapter->progress.last_read});
    store_mark(b.view.title, chapter->name, read);
}

void book_set_language(const char *code)
{
    if (!b.view.listed || b.view.reading >= 0 || strlen(code) >= sizeof b.view.stored.language)
        return;
    strcpy(b.view.stored.language, code);
    store_set_language(b.view.title, code);
    combine();
}

void book_set_source(int source)
{
    if (!b.view.listed || b.view.reading >= 0 || source < 0 ||
        source >= b.view.stored.source_count)
        return;
    b.view.stored.source = b.view.stored.sources[source].id;
    store_set_source(b.view.title, b.view.stored.source);
    combine();
}

void book_choose(int chapter, const Offer *offer)
{
    if (chapter < 0 || chapter >= b.view.chapter_count || b.view.reading >= 0)
        return;
    const char *name = b.view.chapters[chapter].name;
    StoredChapter *known = store_chapter(&b.view.stored, name);
    if (known)
        known->choice = offer ? offer->id : 0;
    store_choose(b.view.title, name, offer ? offer->id : 0);
    combine();
}

int book_next(const Book *book, bool *started)
{
    int last = -1; // read most recently
    for (int i = 0; i < book->chapter_count; i++) {
        int64_t time = book->chapters[i].progress.last_read;
        if (time > 0 && (last < 0 || time > book->chapters[last].progress.last_read))
            last = i;
    }
    *started = last >= 0;
    if (last >= 0) {
        const Progress *progress = &book->chapters[last].progress;
        if (!progress->read || progress->page > 0 || progress->place > 0)
            return last;
    }
    // Onward from there, then whatever was skipped before.
    for (int i = 1; i <= book->chapter_count; i++) {
        int index = (last + i) % book->chapter_count;
        const Chapter *chapter = &book->chapters[index];
        if (!chapter->progress.read && (!chapter->path || book_can_read(book, index)))
            return index;
    }
    return -1;
}

void book_reload(void)
{
    if (!b.view.title)
        return;
    b.reloading = b.view.listed; // otherwise the first answer has yet to come
    store_load(b.view.title);
}

void book_renamed(void)
{
    b.outdated = b.view.listed; // a chapter may be called like the manga
}

void book_add_pages(const char *manga, const char *name, int pages, int64_t offer)
{
    if (!b.view.listed || strcmp(b.view.title, manga) != 0)
        return;
    StoredChapter *known = store_chapter(&b.view.stored, name);
    if (known)
        known->origin = offer;
    for (int i = 0; i < b.view.chapter_count; i++) {
        Chapter *chapter = &b.view.chapters[i];
        if (chapter->path || strcmp(chapter->name, name) != 0)
            continue;
        chapter->path = fs_join(b.path, name);
        chapter->pages = pages;
        const Offer *origin = store_offer(&b.view.stored, offer);
        chapter->offer = origin ? origin : chapter->offer;
        if (i == b.view.reading)
            b.view.damaged = false;
        break;
    }
    if (b.reloading)
        store_load(b.view.title); // the answer on its way does not have this yet
}

void book_remove_pages(const char *manga, const char *name)
{
    if (!b.view.title || strcmp(b.view.title, manga) != 0)
        return;
    for (int i = 0; i < b.view.chapter_count; i++) {
        Chapter *chapter = &b.view.chapters[i];
        if (!chapter->path || strcmp(chapter->name, name) != 0)
            continue;
        free(chapter->path);
        chapter->path = NULL;
        chapter->archive = false;
        chapter->pages = 0;
        chapter->offer = chapter->offer_count ? chapter->offers[0] : NULL;
        if (i == b.view.reading) { // goes on without the files, see app_download_again
            chapter->offer = b.view.online;
            for (int k = 0; k < b.view.page_count; k++)
                b.view.pages[k].online = true;
        }
        b.outdated = true; // if nobody else has it, it goes from the list
        break;
    }
}

int64_t book_choice(int chapter)
{
    const StoredChapter *known = store_find_chapter(&b.view.stored,
                                                    b.view.chapters[chapter].name);
    return known ? known->choice : 0;
}

// Puts a page at this place in the queue, and moves the place on by one, unless it is
// loaded or a thread has it already. Returns whether it is new there. With the lock held.
static bool enqueue(int index, int *place)
{
    if (index < 0 || index >= b.view.page_count)
        return false;
    Job *job;
    int from = *place;
    Page *page = &b.view.pages[index];
    bool is_new = page->state == PAGE_UNLOADED;
    if (is_new) {
        const Chapter *chapter = &b.view.chapters[b.view.reading];
        const char *path = chapter->path, *name = page->name;
        FetchName file;
        if (page->online) {
            if (b.asked)
                return false;
            OnlinePage there = online_page(index, file, &page->error);
            if (there == ONLINE_BROKEN)
                page->state = PAGE_BROKEN;
            if (there != ONLINE_HERE)
                return false; // it is not on the disk yet
            path = online_folder();
            name = file;
        }
        job = *place < MAX_QUEUE ? new_job(LOAD_PAGE, index, copy_text(path)) : NULL;
        if (!job)
            return false;
        job->archive = chapter->archive && !page->online;
        job->name = copy_text(name);
        if (!job->name) {
            free_job(job);
            return false;
        }
        cut_queue(MAX_QUEUE - 1);
        job->generation = b.generation;
        b.view.pages[index].state = PAGE_LOADING;
        from = b.queued++;
    } else {
        while (from < b.queued && b.queue[from]->index != index)
            from++;
        if (from == b.queued)
            return false;
        job = b.queue[from];
    }
    memmove(&b.queue[*place + 1], &b.queue[*place], (size_t)(from - *place) * sizeof *b.queue);
    b.queue[(*place)++] = job;
    return is_new;
}

// How many bytes a page takes once loaded. The largest one so far stands in for those
// that are not known yet, because pages of a chapter tend to be alike.
static size_t page_memory(int index, size_t largest)
{
    const Page *page = &b.view.pages[index];
    if (page->state == PAGE_BROKEN)
        return 0;
    size_t size = (size_t)page->width * (size_t)page->height * sizeof(uint32_t);
    return size ? size : largest;
}

// Is there room for this page too? The one closest to the screen always gets it.
static bool make_room(int index, size_t largest, bool closest, size_t *used)
{
    bool limited = !settings_get()->whole_chapter;
    if (index < 0 || index >= b.view.page_count)
        return false;
    size_t size = page_memory(index, largest);
    if (limited && !closest && *used + size > MAX_MEMORY)
        return false;
    *used += size;
    return true;
}

void book_pictures_lost(void)
{
    for (int i = 0; i < b.view.page_count; i++) {
        Page *page = &b.view.pages[i];
        bool lost = false;
        for (int part = 0; part < page->part_count; part++)
            lost = lost || page->parts[part].texture;
        if (lost)
            free_page(page);
    }
}

// Has the website send the pages that are not on the disk, in the same order.
static void want_online(int first, int last, int before, int after)
{
    int pages[64], count = 0;
    enum { MOST = sizeof pages / sizeof *pages - 1 }; // two are added at a time
    after = after > AHEAD ? after : AHEAD;
    for (int i = first; i <= last && count < MOST; i++)
        if (i < b.view.page_count && b.view.pages[i].online)
            pages[count++] = i;
    for (int i = 1; (i <= before || i <= after) && count < MOST; i++) {
        if (i <= after && last + i < b.view.page_count && b.view.pages[last + i].online)
            pages[count++] = last + i;
        if (i <= before && first - i >= 0 && b.view.pages[first - i].online)
            pages[count++] = first - i;
    }
    online_want(pages, count);
}

void book_want(int first, int last, int before, int after)
{
    size_t largest = 0, used = 0;
    if (settings_get()->whole_chapter) // more than fit in the queue follow later
        before = after = b.view.page_count;
    if (b.view.online && !b.asked)
        want_online(first, last, before, after);
    for (int i = 0; i < b.view.page_count; i++) {
        size_t size = page_memory(i, 0);
        largest = size > largest ? size : largest;
    }
    for (int i = first; i <= last; i++)
        used += page_memory(i, largest);

    // Go outwards from there until the memory is used up. Pages that are only kept
    // are one more on either side, so that going back and forth loads nothing.
    b.keep_first = first;
    b.keep_last = last;
    bool down = true, up = true;
    for (int i = 1; down || up; i++) {
        down = down && i <= after + 1 && make_room(last + i, largest, i == 1 && after, &used);
        b.keep_last += down;
        up = up && i <= before + 1 && make_room(first - i, largest, i == 1 && before, &used);
        b.keep_first -= up;
    }
    for (int i = 0; i < b.view.page_count; i++)
        if (b.view.pages[i].state == PAGE_LOADED && !worth_keeping(i))
            free_page(&b.view.pages[i]);

    mutex_lock(&b.lock);
    int place = 0;
    bool news = false;
    for (int i = first; i <= last; i++)
        news = enqueue(i, &place) || news;
    // As long as no size is known, wait for the first page to tell. Only the next one is
    // loaded at the same time: it would be in any case.
    if (!largest && first < b.view.page_count && b.view.pages[first].state != PAGE_BROKEN) {
        before = 0;
        after = after > 0;
    }
    for (int i = 1; i <= before || i <= after; i++) {
        if (i <= after && last + i <= b.keep_last)
            news = enqueue(last + i, &place) || news;
        if (i <= before && first - i >= b.keep_first)
            news = enqueue(first - i, &place) || news;
    }
    cut_queue(place); // the rest is not wanted any more
    mutex_unlock(&b.lock);
    if (news)
        condition_wake_all(&b.work);
}
