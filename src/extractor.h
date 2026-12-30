// Websites that manga can be downloaded from. To add one, write an Extractor in a
// file of its own and put it in the list in extractor.c. All of this runs on
// background threads, except where it says otherwise.
#ifndef EXTRACTOR_H
#define EXTRACTOR_H

#include "http.h"
#include "json.h"
#include "pool.h"
#include "store.h"
#include "thread.h"

// What an extractor works with: one thread's access to the web.
typedef struct {
    Http *http;
    bool (*stop)(void *context); // true: give up, nobody needs the result any more
    void *context;
} Session;

typedef struct {
    const char *title;
    const char *cover; // address of a picture, or NULL
    SiteManga manga;   // its arrays are made with array_grow
    Pool *texts;       // holds the strings
} FoundManga;

typedef struct {
    const char **urls; // of the pictures, in order; made with array_grow
    int count;
    Pool *texts;
} FoundPages;

// How one attempt to load a page went.
typedef struct {
    const char *url;
    bool ok;
    bool cached; // see HttpAnswer
    size_t size;
    int milliseconds;
} PageReport;

typedef struct {
    const char *name; // for people, and in the database
    const char *host; // for people: where to copy links from

    // Is this a link to a manga on this site? Any thread.
    bool (*matches)(const char *link);

    // These return NULL, or what went wrong, as a sentence for people. What was
    // found has to be freed either way. `language` is the one the user prefers,
    // for the title.
    const char *(*find_manga)(Session *session, const char *link, const char *language,
                              FoundManga *found);
    const char *(*find_pages)(Session *session, const char *chapter, FoundPages *found);

    // For sites that want to know, or NULL. Called some time later, when there is
    // nothing better to do. Returns false if the site does not take it.
    bool (*report)(Session *session, const PageReport *page);
} Extractor;

// Any thread. NULL if there is none.
const Extractor *extractor_for(const char *link);
const Extractor *extractor_called(const char *name);
extern const Extractor *const extractors[];
extern const int extractor_count;

void found_manga_free(FoundManga *found);
void found_pages_free(FoundPages *found);

// ---------------------------------------------------------------- For extractors

// Keeps requests of all threads together apart, for sites with a limit.
typedef struct {
    Mutex lock;
    uint64_t next; // when the next request may start, ns
    int apart;     // ms
} Pace;
#define PACE(milliseconds) {.lock = MUTEX_INIT, .apart = milliseconds}

void session_wait(Session *session, int milliseconds); // shorter if it is to stop
void session_pace(Session *session, Pace *pace);

typedef struct {
    JsonDoc doc;
    unsigned char *data;
} JsonAnswer;

// Asks for JSON, again if the site is busy. Returns NULL or what went wrong.
const char *session_json(Session *session, Pace *pace, const char *url, JsonAnswer *answer);
void json_answer_free(JsonAnswer *answer);

extern const char out_of_memory[];
extern const char was_stopped[];

#endif
