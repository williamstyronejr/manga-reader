#include "extractor.h"
#include "platform.h"

#include <stdlib.h>
#include <string.h>

extern const Extractor mangadex;

const Extractor *const extractors[] = {&mangadex};
const int extractor_count = sizeof extractors / sizeof *extractors;

const char out_of_memory[] = "There is not enough memory";
const char was_stopped[] = "Stopped";
static const char too_many[] = "The site wants us to come back later";
static const char has_problem[] = "The site has a problem";
static const char is_down[] = "The site is down for now, maybe for maintenance";
static const char *const not_reached[] = {
    [HTTP_FAILED] = "The site cannot be reached",
    [HTTP_NO_ADDRESS] = "The address of the site was not found",
    [HTTP_NO_CONNECTION] = "The site does not answer",
    [HTTP_WRONG_DATE] = "Its certificate is not valid today, or the clock of this computer is wrong",
    [HTTP_NOT_TRUSTED] = "This computer does not trust its certificate",
    [HTTP_NOT_SECURE] = "There is no secure connection to the site",
};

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
    free((void *)found->manga.titles);
    pool_free(found->texts);
    *found = (FoundManga){0};
}

void found_pages_free(FoundPages *found)
{
    free((void *)found->urls);
    pool_free(found->texts);
    *found = (FoundPages){0};
}

void found_list_free(FoundList *found)
{
    free(found->entries);
    pool_free(found->texts);
    *found = (FoundList){0};
}

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

bool contains_words(const char *text, const char *words)
{
    for (words += strspn(words, " "); *words; words += strspn(words, " ")) {
        size_t length = strcspn(words, " "), same = 0;
        for (const char *t = text; *t && same < length; t++)
            for (same = 0; same < length && lower(t[same]) == lower(words[same]);)
                same++;
        if (same < length)
            return false;
        words += length;
    }
    return true;
}

const char *encode_words(Pool **pool, const char *words)
{
    char *out = malloc(strlen(words) * 3 + 1), *to = out;
    if (!out)
        return NULL;
    for (const unsigned char *c = (const unsigned char *)words; *c; c++) {
        static const char digits[] = "0123456789ABCDEF";
        if ((*c >= '0' && *c <= '9') || (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z')) {
            *to++ = (char)*c;
        } else {
            *to++ = '%';
            *to++ = digits[*c >> 4];
            *to++ = digits[*c & 15];
        }
    }
    *to = 0;
    const char *text = pool_text(pool, out);
    free(out);
    return text;
}

void make_paragraph(char *text, size_t limit)
{
    char *line = strstr(text, "\n---"); // what follows is about links and the like
    if (line)
        *line = 0;
    char *to = text;
    for (const char *c = text; *c; c++) {
        if (*c == '*' || *c == '[')
            continue;
        if (*c == ']') { // of "[text](address)" only the text is left
            const char *end = c[1] == '(' ? strchr(c, ')') : NULL;
            c = end ? end : c;
            continue;
        }
        bool space = (unsigned char)*c <= ' ';
        if (!space)
            *to++ = *c;
        else if (to > text && to[-1] != ' ')
            *to++ = ' ';
    }
    while (to > text && to[-1] == ' ')
        to--;
    *to = 0;
    if ((size_t)(to - text) <= limit)
        return;
    to = text + limit;
    while (to > text && *to != ' ')
        to--;
    if (to == text) // no spaces, so end with a whole letter
        for (to = text + limit; to > text && ((unsigned char)*to & 0xC0) == 0x80;)
            to--;
    strcpy(to, "...");
}

const char *publication_name(PublicationState state)
{
    switch (state) {
    case PUBLICATION_ONGOING:
        return "Ongoing";
    case PUBLICATION_COMPLETED:
        return "Completed";
    case PUBLICATION_ON_HIATUS:
        return "On hiatus";
    case PUBLICATION_CANCELLED:
        return "Cancelled";
    default:
        return "";
    }
}

bool error_is_temporary(const char *error)
{
    for (size_t i = 0; i < sizeof not_reached / sizeof *not_reached; i++)
        if (error == not_reached[i])
            return true;
    return error == was_stopped || error == too_many || error == has_problem || error == is_down;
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
            error = too_many;
            if (got.wait > MAX_WAIT)
                break;
            postpone(pace, got.wait ? got.wait + 1 : 5);
        } else if (got.status == 0 || got.status >= 500) {
            error = got.status == 503 ? is_down
                    : got.status      ? has_problem
                                      : not_reached[got.problem];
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
