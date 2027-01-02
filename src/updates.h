// Finds out whether the websites have more chapters of the manga in the library: some time
// after it is opened, twice a day while it stays open, and when the user asks. One background
// thread does it, one manga after the other, so that downloads do not have to wait. These
// functions are for the main thread and never wait.
#ifndef UPDATES_H
#define UPDATES_H

#include "extractor.h"

typedef enum {
    UPDATES_QUIET, // nothing to tell
    UPDATES_BEGUN,
    UPDATES_OVER, // all that was found has been taken
} UpdatesEvent;

// About the check that has begun or is over.
typedef struct {
    bool by_user;      // who has asked for it
    bool first;        // since the library was opened
    const char *error; // why it is not complete, or NULL
    const char *site;  // that this is about
} UpdatesInfo;

typedef struct {
    char *manga; // its folder. It may be gone by now
    FoundManga found;
    bool only_publication; // the chapters are still the same: of `found`, only that and the
                           // address are there
} Update;

void updates_start(void); // another library is open
void updates_stop(void);  // what was not taken is found again the next time
// The user wants to know now. Returns whether a check was already under way.
bool updates_check(void);

// Call it for every frame and in between, see AppDesc. Asks for the next call itself.
// `by_itself`: whether to check without being asked.
UpdatesEvent updates_run(bool by_itself, UpdatesInfo *info);
bool updates_take(Update *update); // a manga that has changed; free it with updates_free
void updates_free(Update *update);

#endif
