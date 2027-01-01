// Finds manga on a website, on background threads. These functions are for the main
// thread and never wait.
#ifndef SEARCH_H
#define SEARCH_H

#include <stdbool.h>

#include "draw.h"
#include "extractor.h"

enum { SEARCH_COVER_W = 128, SEARCH_COVER_H = 192 };

typedef enum { SEARCH_NONE, SEARCH_RUNNING, SEARCH_DONE, SEARCH_FAILED } SearchState;

typedef struct {
    FoundEntry about;
    Image cover; // empty until it has been loaded
    float fade;  // for the view: 0 when the cover arrives, 1 once it is fully shown
    bool asked;  // for the cover
} SearchResult;

typedef struct {
    SearchState state;
    const char *error; // if it failed
    // While a search is running, these are still those of the last one.
    SearchResult *results;
    int count;
    bool more;  // than these; see search_more
    int serial; // another number whenever the results are others
} Search;

// Forgets about the search before. Without words there is nothing to find.
void search_for(const Extractor *site, const char *words, const char *language, bool erotica);
void search_more(void);                       // adds to the results, unless it is at it already
void search_want_covers(int first, int last); // the results from first up to last
const Search *search_update(void);            // takes in what has arrived
void search_pictures_lost(void);             // see AppDesc
void search_stop(void);

#endif
