#include "extractor.h"
#include "platform.h"

#include <stdlib.h>
#include <string.h>

extern const Extractor mangadex;

const Extractor *const extractors[] = {&mangadex};
const int extractor_count = sizeof extractors / sizeof *extractors;

const char out_of_memory[] = "There is not enough memory";
const char was_stopped[] = "Stopped";

enum { MAX_JSON = 64 << 20, MAX_WAIT = 90 }; // the latter in seconds

const Extractor *extractor_for(const char *link)
{
    for (int i = 0; i < extractor_count; i++)
        if (extractors[i]->matches(link))
            return extractors[i];
    return NULL;
}

const Extractor *extractor_called(const char *name)
{
    for (int i = 0; i < extractor_count; i++)
        if (strcmp(extractors[i]->name, name) == 0)
            return extractors[i];
    return NULL;
}

void found_manga_free(FoundManga *found)
{
    free((void *)found->manga.tags);
    free((void *)found->manga.chapters);
    pool_free(found->texts);
    *found = (FoundManga){0};
}

void found_pages_free(FoundPages *found)
{
    free((void *)found->urls);
    pool_free(found->texts);
    *found = (FoundPages){0};
}

void session_wait(Session *session, int milliseconds)
{
    uint64_t end = plat_now_ns() + (uint64_t)milliseconds * 1000000u;
    while (!session->stop(session->context) && plat_now_ns() < end)
        thread_sleep(20);
}

void session_pace(Session *session, Pace *pace)
{
    mutex_lock(&pace->lock);
    uint64_t now = plat_now_ns(), start = pace->next > now ? pace->next : now;
    pace->next = start + (uint64_t)pace->apart * 1000000u;
    mutex_unlock(&pace->lock);
    session_wait(session, (int)((start - now) / 1000000u));
}

// Nobody asks before that time.
static void postpone(Pace *pace, int seconds)
{
    uint64_t until = plat_now_ns() + (uint64_t)seconds * 1000000000u;
    mutex_lock(&pace->lock);
    if (pace->next < until)
        pace->next = until;
    mutex_unlock(&pace->lock);
}

const char *session_json(Session *session, Pace *pace, const char *url, JsonAnswer *answer)
{
    const char *error = NULL;
    *answer = (JsonAnswer){0};
    for (int attempt = 0; attempt < 4; attempt++) {
        session_pace(session, pace);
        if (session->stop(session->context))
            return was_stopped;
        HttpAnswer got = http_fetch(session->http, url, NULL, MAX_JSON, session->stop,
                                    session->context);
        if (got.status == 200) {
            answer->data = got.data;
            answer->doc = json_parse((char *)got.data);
            if (answer->doc.root)
                return NULL;
            json_answer_free(answer);
            return "The site gave an answer that makes no sense";
        }
        free(got.data);
        if (got.status == 429) { // too many requests
            error = "The site wants us to come back later";
            if (got.wait > MAX_WAIT)
                break;
            postpone(pace, got.wait ? got.wait + 1 : 5);
        } else if (got.status == 0 || got.status >= 500) {
            error = got.status ? "The site has a problem" : "The site cannot be reached";
            postpone(pace, 1 << attempt);
        } else {
            return got.status == 404   ? "The site does not have this"
                   : got.status == 403 ? "The site does not let us in"
                                       : "The site did not understand us";
        }
    }
    return error;
}

void json_answer_free(JsonAnswer *answer)
{
    json_free(&answer->doc);
    free(answer->data);
    *answer = (JsonAnswer){0};
}
