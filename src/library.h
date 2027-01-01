// The manga on disk: one folder per manga inside the library folder, each with
// chapter folders or pages. Everything slow happens on background threads, which
// call plat_wake() when there is news; these functions are for the main thread
// and never wait for the disk.
#ifndef LIBRARY_H
#define LIBRARY_H

#include <stdbool.h>
#include <stdint.h>

#include "draw.h"
#include "store.h"

typedef enum { MANGA_UNLOADED, MANGA_LOADING, MANGA_LOADED } MangaState;

// A picture of the cover that is so small that only its colors are left.
enum { GLOW_W = 4, GLOW_H = 6 };

typedef struct {
    char *title;        // the name of its folder, which tells it from the others
    const char *chosen; // what the user wants to see instead, or NULL
    MangaState state;
    bool outdated; // has changed while loading, so it has to be loaded again
    // What follows can be shown. Stays so while it is loaded once more after a change.
    bool known;
    int chapters;
    Image cover;      // empty if there is none
    uint64_t picture; // the file that the cover is from, see cover_id
    uint32_t glow[GLOW_W * GLOW_H]; // the colors of that picture, as long as it is not 0
    float fade;   // for the view: 0 when a cover arrives, 1 once it is fully shown
    float grow;   // for the view: 1 while the pointer is on the card
} Manga;

typedef enum { LIBRARY_SCANNING, LIBRARY_READY, LIBRARY_MISSING } LibraryState;

typedef struct {
    LibraryState state;
    Manga *manga; // sorted by what is shown
    int count;
    const char *path;
    int serial; // another number whenever other manga are in the list, or have other names
} Library;

void library_start(const char *path); // begins scanning
void library_stop(void);
void library_rescan(void);

// Takes in what the background threads have finished. The result is valid until
// the next call.
Library *library_update(void);
const char *library_path(void);
// Its chapters or cover have changed. What is known is shown until there is news.
void library_reload(const char *title);
void library_pictures_lost(void); // see AppDesc; those that are wanted are loaded again
void library_remove(const char *title); // it is not on disk any more
Manga *library_find(const char *title); // NULL if there is none
// The CHOSEN_NAMES, which belong to the library from now on. The list may get another order,
// so not while drawing.
void library_set_names(StoredNames chosen);
const char *manga_name(const Manga *manga); // to show
const char *library_name(const char *title); // the same; the title itself if there is none

// Says which part of the list matters now: [first, last) is loaded, nearest to
// the start first, and covers outside [keep_first, keep_last) are dropped. If only some of
// the manga are shown, `only` has their positions, in rising order, and the numbers are
// about those; otherwise it is NULL.
void library_want(const int *only, int first, int last, int keep_first, int keep_last);
// Call this right before it: these few are on screen as well, wherever they are in the list.
enum { MAX_ALSO_WANTED = 8 };
void library_want_also(const int *places, int count);

#endif
