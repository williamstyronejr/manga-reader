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

// A manga that a search has found.
typedef struct {
    const char *title;
    const char *other_title; // that people may know better; may be ""
    const char *titles;      // all of them, with line breaks in between
    const char *url;         // what find_manga takes
    const char *cover;       // address of a small picture, or NULL
    const char *authors;     // may be "", like the next two
    const char *status;      // such as "Completed"
    const char *about;       // one paragraph
    int year;                // 0 if unknown
    bool in_language;        // has chapters in the language of the user
} FoundEntry;

typedef struct {
    FoundEntry *entries; // the best first; made with array_grow
    int count;
    bool more;           // than these
    Pool *texts;
} FoundList;

typedef struct {
    const char *words;
    const char *language; // of the user
    bool erotica;         // whether to include that, if the site tells it apart
    int skip;             // so many of the results; for the next page
} SearchQuery;

// How one attempt to load a page went.
typedef struct {
    const char *url;
    bool ok;
    bool cached; // see HttpAnswer
    size_t size;
    int milliseconds;
} PageReport;

enum { MAX_MARKS = 100 };

// What can be found out about many manga at once.
typedef struct {
    const char *mark; // see SiteManga; NULL if the site does not know that manga
    Publication publication;
} SiteMark;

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
    // NULL if the site has no search.
    const char *(*search)(Session *session, const SearchQuery *query, FoundList *found);

    // Which of many manga have more chapters now, without asking for each: sets marks[i] to
    // what find_manga would give for links[i], or leaves it as it is if the site does not
    // know that manga. There are no more than MAX_MARKS. NULL if the site has no such thing.
    const char *(*find_marks)(Session *session, const char *const *links, int count,
                              SiteMark *marks, Pool **texts);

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
void found_list_free(FoundList *found);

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

// Whether all of these words, or beginnings of words, are somewhere in the text. Only
// for A to Z it does not matter whether they are capitals.
bool contains_words(const char *text, const char *words);
// For use in an address, or NULL if out of memory.
const char *encode_words(Pool **pool, const char *words);
// Makes one paragraph out of a longer text with simple Markdown, about `limit` bytes
// at most. Changes the text.
void make_paragraph(char *text, size_t limit);

const char *publication_name(PublicationState state); // for people; "" if it is not known

extern const char out_of_memory[];
extern const char was_stopped[];
// Whether it may well work at another time: the connection or the site is down.
bool error_is_temporary(const char *error);

#endif
