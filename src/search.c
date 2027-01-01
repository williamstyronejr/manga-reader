#include "search.h"
#include "cover.h"
#include "platform.h"
#include "thread.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { WORKERS = 3, MAX_COVER = 8 << 20, MAX_RESULTS = 400 };

// One page of results, or the cover of one of them.
typedef struct Job {
    struct Job *next;
    int generation; // of the search it is for
    const Extractor *site;
    char *words;  // NULL: this is for a cover
    char *cover;  // its address
    char language[16];
    bool erotica;
    int index;    // of the first result, or of the one with the cover

    const char *error;
    FoundList found;
    uint32_t *pixels;
} Job;

static struct {
    Search view;
    const Extractor *site;
    char *words;
    char language[16];
    bool erotica;
    int asked; // how many results the site was asked for so far, with those it repeated
    bool adding; // the page on its way goes after the others
    Pool **texts; // of the results
    int text_count;

    Mutex lock; // guards everything below
    Condition work;
    bool quit;
    int generation;
    Job *jobs;    // results before covers, otherwise in the order they were asked for
    Job *results; // latest first

    Thread threads[WORKERS]; // started when first needed
    int thread_count;
} s = {.lock = MUTEX_INIT, .work = CONDITION_INIT};

static char *copy_text(const char *text)
{
    size_t size = strlen(text) + 1;
    char *copy = malloc(size);
    return copy ? memcpy(copy, text, size) : NULL;
}

static void free_job(Job *job)
{
    found_list_free(&job->found);
    free(job->words);
    free(job->cover);
    free(job->pixels);
    free(job);
}

static void free_jobs(Job **list)
{
    while (*list) {
        Job *next = (*list)->next;
        free_job(*list);
        *list = next;
    }
}

// ---------------------------------------------------------------- Background

static bool should_stop(void *context)
{
    const Job *job = context;
    mutex_lock(&s.lock);
    bool stop = s.quit || job->generation != s.generation;
    mutex_unlock(&s.lock);
    return stop;
}

static void work_on(Session *session, Job *job)
{
    session->context = job;
    if (!session->http) {
        job->error = "This system has nothing to search with";
    } else if (job->words) {
        SearchQuery query = {job->words, job->language, job->erotica, job->index};
        job->error = job->site->search(session, &query, &job->found);
    } else {
        HttpAnswer answer = http_fetch(session->http, job->cover, NULL, MAX_COVER, should_stop,
                                       job);
        if (answer.status == 200)
            job->pixels = cover_decode(answer.data, answer.size, SEARCH_COVER_W, SEARCH_COVER_H);
        free(answer.data);
    }
}

THREAD_FUNCTION(worker)
{
    (void)arg;
    thread_lower_priority();
    Session session = {.http = http_open(), .stop = should_stop};
    mutex_lock(&s.lock);
    while (!s.quit) {
        Job *job = s.jobs;
        if (!job) {
            condition_wait(&s.work, &s.lock);
            continue;
        }
        s.jobs = job->next;
        mutex_unlock(&s.lock);
        work_on(&session, job);
        mutex_lock(&s.lock);
        job->next = s.results;
        s.results = job;
        mutex_unlock(&s.lock);
        plat_wake();
        mutex_lock(&s.lock);
    }
    mutex_unlock(&s.lock);
    http_close(session.http);
    return 0;
}

// ---------------------------------------------------------------- Main thread

static void add_job(Job job)
{
    Job *copy = malloc(sizeof *copy);
    if (!copy || !(job.words || job.cover)) {
        free(copy);
        free(job.words);
        free(job.cover);
        return;
    }
    snprintf(job.language, sizeof job.language, "%s", s.language);
    job.site = s.site;
    job.erotica = s.erotica;
    mutex_lock(&s.lock);
    job.generation = s.generation;
    *copy = job;
    Job **link = &s.jobs;
    while (*link && !(job.words && (*link)->cover))
        link = &(*link)->next;
    copy->next = *link;
    *link = copy;
    mutex_unlock(&s.lock);
    condition_wake_all(&s.work);
    while (s.thread_count < WORKERS && thread_start(&s.threads[s.thread_count], worker, NULL))
        s.thread_count++;
}

static void forget_results(void)
{
    for (int i = 0; i < s.view.count; i++)
        image_free(&s.view.results[i].cover);
    free(s.view.results);
    s.view.results = NULL;
    s.view.count = 0;
    s.view.more = false;
    s.view.serial++;
    for (int i = 0; i < s.text_count; i++)
        pool_free(s.texts[i]);
    free(s.texts);
    s.texts = NULL;
    s.text_count = 0;
}

void search_for(const Extractor *site, const char *words, const char *language, bool erotica)
{
    mutex_lock(&s.lock);
    s.generation++;
    free_jobs(&s.jobs);
    mutex_unlock(&s.lock);
    s.view.error = NULL;
    s.view.more = false;
    s.adding = false;
    s.asked = 0;
    s.site = site;
    s.erotica = erotica;
    snprintf(s.language, sizeof s.language, "%s", language);
    free(s.words);
    s.words = words[strspn(words, " ")] ? copy_text(words) : NULL;
    if (!s.words || !site->search) {
        s.view.state = SEARCH_NONE;
        forget_results();
        return;
    }
    s.view.state = SEARCH_RUNNING;
    add_job((Job){.words = copy_text(s.words)});
}

void search_more(void)
{
    if (s.view.state == SEARCH_RUNNING || !s.view.more || !s.words)
        return;
    s.view.state = SEARCH_RUNNING;
    s.adding = true;
    add_job((Job){.words = copy_text(s.words), .index = s.asked});
}

void search_want_covers(int first, int last)
{
    if (s.view.state == SEARCH_RUNNING && !s.adding)
        return; // these are about to go
    for (int i = first < 0 ? 0 : first; i < last && i < s.view.count; i++) {
        SearchResult *result = &s.view.results[i];
        if (!result->asked && result->about.cover)
            add_job((Job){.cover = copy_text(result->about.cover), .index = i});
        result->asked = true;
    }
}

void search_pictures_lost(void)
{
    for (int i = 0; i < s.view.count; i++) {
        SearchResult *result = &s.view.results[i];
        if (!result->cover.texture)
            continue;
        image_free(&result->cover);
        result->fade = 0;
        result->asked = false;
    }
}

static bool known(const char *url)
{
    for (int i = 0; i < s.view.count; i++)
        if (strcmp(s.view.results[i].about.url, url) == 0)
            return true;
    return false;
}

static void take_page(Job *job)
{
    if (!s.adding)
        forget_results();
    s.view.state = job->error ? SEARCH_FAILED : SEARCH_DONE;
    s.view.error = job->error;
    s.view.more = job->error && s.adding; // it can be tried again
    if (job->error || !array_grow(&s.texts, s.text_count, sizeof *s.texts))
        return;
    s.texts[s.text_count++] = job->found.texts;
    job->found.texts = NULL; // now ours
    for (int i = 0; i < job->found.count; i++) {
        // The next page can start with something from the last, if the order on the
        // site has changed in between.
        if (known(job->found.entries[i].url))
            continue;
        if (!array_grow(&s.view.results, s.view.count, sizeof *s.view.results))
            return;
        s.view.results[s.view.count++] = (SearchResult){.about = job->found.entries[i]};
    }
    s.asked = job->index + job->found.count;
    s.view.more = job->found.more && job->found.count && s.view.count < MAX_RESULTS;
}

const Search *search_update(void)
{
    mutex_lock(&s.lock);
    Job *results = s.results;
    s.results = NULL;
    int generation = s.generation;
    mutex_unlock(&s.lock);

    while (results) {
        Job *job = results;
        results = job->next;
        if (job->generation == generation) {
            if (job->words) {
                take_page(job);
            } else if (job->pixels && job->index < s.view.count) {
                s.view.results[job->index].cover = (Image){
                    .width = SEARCH_COVER_W, .height = SEARCH_COVER_H, .pixels = job->pixels};
                job->pixels = NULL; // now ours
            }
        }
        free_job(job);
    }
    return &s.view;
}

void search_stop(void)
{
    mutex_lock(&s.lock);
    s.quit = true;
    mutex_unlock(&s.lock);
    condition_wake_all(&s.work);
    for (int i = 0; i < s.thread_count; i++)
        thread_join(s.threads[i]);
    s.thread_count = 0;
    s.quit = false; // the tests start over
    free_jobs(&s.jobs);
    free_jobs(&s.results);
    forget_results();
    free(s.words);
    s.words = NULL;
    s.view = (Search){.serial = s.view.serial};
}
