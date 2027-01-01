// What downloads and reading online have in common: getting the pages of a chapter into a
// folder, as "001.jpg" and so on. For background threads, except where it says otherwise.
#ifndef FETCH_H
#define FETCH_H

#include "extractor.h"

enum { MAX_PICTURE = 64 << 20 };
typedef char FetchName[16]; // of the file with a page

// Loads a picture and saves it as "<name>.<what it really is>", which goes to `file` if that is
// not NULL. Returns whether it was one; then `error` still tells if it could not be saved.
bool fetch_save(const HttpAnswer *answer, const char *folder, const char *name, char *file,
                const char **error);
// Gets one page, counted from 0, and remembers to tell the site how that went. The same return
// value.
bool fetch_page(Session *session, const Extractor *site, const char *url, const char *folder,
                int page, FetchName file, const char **error);
// Which pages are in the folder already. Returns how many, or -1 if it cannot be read.
int fetch_find(const char *folder, FetchName *files, int count);

// For the names of folders: pages from another site or team must not mix.
uint64_t fetch_hash(const char *link);
// Where the pages of a chapter are kept that was read online. malloc'ed, or NULL. Any thread.
char *fetch_cache(const char *link);

// Tells a site how loading one of the pages went. For when there is nothing better to do.
// Returns false if there is nothing to tell, or another thread is at it.
bool fetch_report(Http *http, bool (*stop)(void));
void fetch_forget_reports(void);

#endif
