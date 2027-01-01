// The pages of the one chapter that is being read from its website instead of the disk. They go
// to a folder in the cache, from where they are shown like any others, and stay there for a
// while: reading it again, or downloading it, does not load them again. Except where noted,
// these functions are for the main thread and never wait. Whenever there is something new,
// they call plat_wake.
#ifndef ONLINE_H
#define ONLINE_H

#include <stdbool.h>
#include <stdint.h>

#include "fetch.h"

// Can chapters be read from this site at all? Any thread.
bool online_knows(const char *site);
// Begins with another chapter, which ends the one before. `link` is the address of the chapter.
void online_open(const char *site, const char *link);
void online_close(void);
void online_stop(void); // before the program ends

typedef enum {
    ONLINE_CLOSED,
    ONLINE_ASKING, // what the pages are
    ONLINE_LISTED,
    ONLINE_FAILED,
} OnlineState;
OnlineState online_state(int *count, const char **error); // of pages; and what went wrong

// The pages that are needed now, the most urgent first. Whatever else is being loaded stops.
void online_want(const int *pages, int count);

typedef enum { ONLINE_WAITING, ONLINE_HERE, ONLINE_BROKEN } OnlinePage;
// Once it is here, `file` is its name in the folder.
OnlinePage online_page(int page, FetchName file, const char **error);
const char *online_folder(void); // good until the next online_open
void online_again(int page);     // loads it once more, if it is broken or its file is

// Is the user waiting for any of it?
bool online_is_busy(void);

// How much is kept, in bytes. When it gets more, the chapters go that were read the longest
// time ago. Only the tests change it.
extern uint64_t online_limit;

#endif
