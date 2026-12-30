// What the user has read, kept in a database. A background thread does the work,
// in the order it was asked for; these functions are for the main thread and
// never wait for the disk.
#ifndef STORE_H
#define STORE_H

#include <stdbool.h>
#include <stdint.h>

// Where the user is in a chapter.
typedef struct {
    int page;    // to go on from; back to 0 once the end was reached
    float place; // how far down that page the window starts, 0 to 1
    bool read;   // to the end, at least once
    int64_t last_read; // ms since 1970, 0: never
} Progress;

typedef struct {
    char *chapter; // name of its folder, or "" for pages without one
    Progress progress;
} StoredChapter;

typedef struct {
    StoredChapter *chapters; // sorted with strcmp; only those that were ever opened
    int count;
} StoredManga;

// The file is only opened once something is asked for.
void store_start(const char *library_path);
void store_stop(void); // finishes what is still to be saved

// Asks for the chapters of a manga. The answer goes to store_take, after a call
// to plat_wake; there always is one, even if the database cannot be used. Only
// the latest question counts.
void store_load(const char *manga);
bool store_take(StoredManga *manga); // free it with store_free
void store_free(StoredManga *manga);
const Progress *store_find(const StoredManga *manga, const char *chapter); // or NULL

// `session` tells one visit to a chapter from the next: the time it began.
void store_save(const char *manga, const char *chapter, Progress progress, int64_t session);
void store_mark(const char *manga, const char *chapter, bool read); // starts over

int64_t store_now(void); // ms since 1970

#endif
