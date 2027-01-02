#include "updates.h"
#include "library.h"
#include "platform.h"
#include "remove.h"
#include "settings.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MINUTE 60000000000u
#define PAUSE (12 * 60 * MINUTE)  // from one check to the next
#define RETRY (15 * MINUTE)       // if the site could not be reached
// The computer may sleep in the meantime, which does not count for plat_redraw_at.
#define LOOK (15 * MINUTE)

typedef struct Found {
    struct Found *next;
    Update update;
} Found;

static struct {
    // Main thread only.
    bool wanted, waiting; // to check, by the user; for the database
    bool running;         // the thread is
    bool any;             // there has been a check of this library
    bool by_user;         // has asked for this one
    uint64_t next;        // when to check again, see plat_elapsed_ns
    Thread thread;

    // Fixed while the thread runs.
    StoredNames links; // without a manga: not about this one
    char language[16];

    Mutex lock; // guards everything below
    bool quit, done;
    const char *error, *site;
    Found *found;
} u = {.lock = MUTEX_INIT};

// ---------------------------------------------------------------- Background

static bool should_stop(void *context)
{
    (void)context;
    mutex_lock(&u.lock);
    bool stop = u.quit;
    mutex_unlock(&u.lock);
    return stop;
}

static void add_found(Found *found)
{
    mutex_lock(&u.lock);
    Found **last = &u.found;
    while (*last)
        last = &(*last)->next;
    *last = found;
    mutex_unlock(&u.lock);
    plat_wake();
}

static Found *new_found(const StoredLink *link)
{
    Found *found = calloc(1, sizeof *found);
    size_t size = strlen(link->manga) + 1;
    char *manga = found ? malloc(size) : NULL;
    if (!manga) {
        free(found);
        return NULL;
    }
    found->update.manga = memcpy(manga, link->manga, size);
    return found;
}

// There are no more chapters, but it may be completed now.
static void compare_publication(const StoredLink *link, Publication now)
{
    const Publication *before = &link->publication;
    if (now.state == before->state && now.last_chapter == before->last_chapter &&
        now.last_volume == before->last_volume)
        return;
    Found *found = new_found(link);
    if (!found)
        return;
    SiteManga *manga = &found->update.found.manga;
    found->update.only_publication = true;
    manga->publication = now;
    manga->url = pool_text(&found->update.found.texts, link->url);
    if (manga->url) {
        add_found(found);
        return;
    }
    updates_free(&found->update);
    free(found);
}

// Returns false if there is no point in asking this site for more.
static bool look_up(Session *session, const Extractor *site, const StoredLink *link)
{
    Found *found = new_found(link);
    if (!found)
        return false;
    const char *error = site->find_manga(session, link->url, u.language, &found->update.found);
    if (error) {
        updates_free(&found->update);
        free(found);
        if (!error_is_temporary(error))
            return true; // only this manga has a problem
        mutex_lock(&u.lock);
        u.error = error;
        u.site = site->name;
        mutex_unlock(&u.lock);
        return false;
    }
    add_found(found);
    return true;
}

// Looks up those of a site that have changed. There are no more than MAX_MARKS.
static bool check(Session *session, const Extractor *site, const StoredLink *const *links,
                  int count)
{
    const char *urls[MAX_MARKS] = {0};
    SiteMark marks[MAX_MARKS] = {0};
    for (int i = 0; i < count; i++)
        urls[i] = links[i]->url;
    Pool *texts = NULL;
    const char *error = site->find_marks
                            ? site->find_marks(session, urls, count, marks, &texts) : NULL;
    bool ok = !error;
    if (error) {
        mutex_lock(&u.lock);
        u.error = error;
        u.site = site->name;
        mutex_unlock(&u.lock);
    }
    for (int i = 0; ok && i < count && !should_stop(NULL); i++) {
        const char *mark = marks[i].mark;
        bool same = site->find_marks &&
                    (!mark || (links[i]->mark && strcmp(mark, links[i]->mark) == 0));
        if (same && mark)
            compare_publication(links[i], marks[i].publication);
        ok = same || look_up(session, site, links[i]);
    }
    pool_free(texts);
    return ok;
}

THREAD_FUNCTION(worker)
{
    (void)arg;
    thread_lower_priority();
    Session session = {.http = http_open(), .stop = should_stop};
    for (int i = 0; i < extractor_count; i++) {
        const StoredLink *links[MAX_MARKS];
        int count = 0;
        bool ok = true;
        for (int k = 0; ok && k < u.links.link_count; k++) {
            const StoredLink *link = &u.links.links[k];
            if (!link->manga || strcmp(link->site, extractors[i]->name) != 0)
                continue;
            links[count++] = link;
            if (count == MAX_MARKS) {
                ok = check(&session, extractors[i], links, count);
                count = 0;
            }
        }
        if (ok && count)
            check(&session, extractors[i], links, count);
    }
    http_close(session.http);
    mutex_lock(&u.lock);
    u.done = true;
    mutex_unlock(&u.lock);
    plat_wake();
    return 0;
}

// ---------------------------------------------------------------- Main thread

void updates_start(void)
{
    u.any = u.wanted = u.waiting = false;
    u.next = 0;
}

void updates_stop(void)
{
    if (u.running) {
        mutex_lock(&u.lock);
        u.quit = true;
        mutex_unlock(&u.lock);
        thread_join(u.thread);
    }
    u.running = u.quit = u.done = false;
    Update update;
    while (updates_take(&update))
        updates_free(&update);
    store_free_names(&u.links);
}

bool updates_check(void)
{
    bool busy = u.waiting || u.running;
    if (busy)
        u.by_user = true; // that one will do
    else
        u.wanted = true;
    return u.running;
}

void updates_free(Update *update)
{
    found_manga_free(&update->found);
    free(update->manga);
    *update = (Update){0};
}

bool updates_take(Update *update)
{
    mutex_lock(&u.lock);
    Found *first = u.found;
    if (first)
        u.found = first->next;
    mutex_unlock(&u.lock);
    if (first)
        *update = first->update;
    free(first);
    return first != NULL;
}

// Returns false if there is nothing to ask for.
static bool begin(void)
{
    int count = 0;
    for (int i = 0; i < u.links.link_count; i++) {
        StoredLink *link = &u.links.links[i];
        // The database also has manga that are gone.
        if (!library_find(link->manga) || remove_is_going(link->manga, NULL) ||
            !extractor_called(link->site))
            link->manga = NULL;
        count += link->manga != NULL;
    }
    u.error = u.site = NULL;
    snprintf(u.language, sizeof u.language, "%s", settings_get()->language);
    u.running = count && thread_start(&u.thread, worker, NULL);
    if (!u.running)
        store_free_names(&u.links);
    return u.running;
}

UpdatesEvent updates_run(bool by_itself, UpdatesInfo *info)
{
    UpdatesEvent event = UPDATES_QUIET;
    uint64_t now = plat_elapsed_ns();
    mutex_lock(&u.lock);
    bool over = u.done && !u.found;
    mutex_unlock(&u.lock);
    if (over) {
        thread_join(u.thread);
        u.running = u.done = false;
        store_free_names(&u.links);
        *info = (UpdatesInfo){u.by_user, !u.any, u.error, u.site};
        event = UPDATES_OVER;
        u.any = true;
        u.next = now + (u.error ? RETRY : PAUSE);
    } else if (!u.running && !u.waiting && (u.wanted || (by_itself && now >= u.next))) {
        u.waiting = true;
        u.by_user = u.wanted;
        u.wanted = false;
        store_load_names(ALL_LINKS);
    }
    if (u.waiting && library_update()->state != LIBRARY_SCANNING &&
        store_take_names(ALL_LINKS, &u.links)) {
        u.waiting = false;
        if (begin()) {
            *info = (UpdatesInfo){.by_user = u.by_user, .first = !u.any};
            event = UPDATES_BEGUN;
        } else {
            u.next = now + PAUSE;
        }
    }
    if (by_itself && !u.running && !u.waiting) {
        uint64_t left = u.next > now ? u.next - now : 0;
        plat_redraw_at(plat_now_ns() + (left < LOOK ? left : LOOK));
    }
    return event;
}
