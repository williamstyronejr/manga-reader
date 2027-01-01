#include "fetch.h"
#include "fs.h"
#include "picture.h"
#include "platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_REPORTS = 200 };
#define REPORT_NS 5000000000u         // that one report may take
#define REPORT_PAUSE_NS 300000000000u // without reports after one has failed

typedef struct Report {
    struct Report *next;
    const Extractor *site;
    PageReport page;
    char url[];
} Report;

static struct {
    Mutex lock;
    Report *first; // the latest
    int count;
    bool busy;      // one thread is; the others have better things to do
    uint64_t pause; // none until then
} reports = {.lock = MUTEX_INIT};

// ---------------------------------------------------------------- Pages

bool fetch_save(const HttpAnswer *answer, const char *folder, const char *name, char *file,
                const char **error)
{
    const char *type = answer->status == 200 ? picture_type(answer->data, answer->size) : NULL;
    FetchName full;
    if (!type)
        return false;
    snprintf(full, sizeof full, "%.9s.%.5s", name, type);
    char *path = fs_join(folder, full);
    if (!path || !fs_write(path, answer->data, answer->size))
        *error = "The picture could not be saved";
    free(path);
    if (file)
        memcpy(file, full, sizeof full);
    return true;
}

static void add_report(const Extractor *site, PageReport page)
{
    size_t size = strlen(page.url) + 1;
    Report *report = site->report ? malloc(sizeof *report + size) : NULL;
    if (!report)
        return;
    *report = (Report){.site = site, .page = page};
    memcpy(report->url, page.url, size);
    report->page.url = report->url;
    mutex_lock(&reports.lock);
    bool wanted = reports.count < MAX_REPORTS && plat_now_ns() >= reports.pause;
    if (wanted) {
        report->next = reports.first;
        reports.first = report;
        reports.count++;
    }
    mutex_unlock(&reports.lock);
    if (!wanted)
        free(report);
}

bool fetch_page(Session *session, const Extractor *site, const char *url, const char *folder,
                int page, FetchName file, const char **error)
{
    char name[16];
    snprintf(name, sizeof name, "%03d", page + 1);
    uint64_t start = plat_now_ns();
    HttpAnswer answer = http_fetch(session->http, url, NULL, MAX_PICTURE, session->stop,
                                   session->context);
    int milliseconds = (int)((plat_now_ns() - start) / 1000000u);
    bool ok = fetch_save(&answer, folder, name, file, error);
    if (!session->stop(session->context))
        add_report(site, (PageReport){url, ok, answer.cached, answer.size, milliseconds});
    free(answer.data);
    return ok;
}

int fetch_find(const char *folder, FetchName *files, int count)
{
    FsList list;
    int found = 0;
    if (!fs_list(folder, &list))
        return -1;
    for (int i = 0; i < list.count; i++) {
        const char *name = list.entries[i].name;
        int page = atoi(name) - 1;
        if (picture_is_supported(name) && page >= 0 && page < count && !files[page][0] &&
            strlen(name) < sizeof *files) {
            strcpy(files[page], name);
            found++;
        }
    }
    fs_list_free(&list);
    return found;
}

uint64_t fetch_hash(const char *link)
{
    uint64_t hash = 14695981039346656037u;
    for (const char *c = link; *c; c++)
        hash = (hash ^ (unsigned char)*c) * 1099511628211u;
    return hash;
}

char *fetch_cache(const char *link)
{
    char name[40], *cache = fs_cache_dir();
    snprintf(name, sizeof name, "pages/%016llx", (unsigned long long)fetch_hash(link));
    char *folder = cache ? fs_join(cache, name) : NULL;
    free(cache);
    return folder;
}

// ---------------------------------------------------------------- Reports

typedef struct {
    bool (*stop)(void);
    uint64_t end;
} Limit;

static bool is_over(void *context)
{
    const Limit *limit = context;
    return limit->stop() || plat_now_ns() > limit->end;
}

static void free_reports(void) // with the lock held
{
    while (reports.first) {
        Report *next = reports.first->next;
        free(reports.first);
        reports.first = next;
    }
    reports.count = 0;
}

void fetch_forget_reports(void)
{
    mutex_lock(&reports.lock);
    free_reports();
    mutex_unlock(&reports.lock);
}

bool fetch_report(Http *http, bool (*stop)(void))
{
    mutex_lock(&reports.lock);
    Report *report = reports.busy ? NULL : reports.first;
    if (report) {
        reports.first = report->next;
        reports.count--;
        reports.busy = true;
    }
    mutex_unlock(&reports.lock);
    if (!report)
        return false;
    Limit limit = {stop, plat_now_ns() + REPORT_NS};
    Session session = {http, is_over, &limit};
    bool ok = report->site->report(&session, &report->page);
    free(report);
    mutex_lock(&reports.lock);
    reports.busy = false;
    if (!ok) {
        reports.pause = plat_now_ns() + REPORT_PAUSE_NS;
        free_reports();
    }
    mutex_unlock(&reports.lock);
    return true;
}
