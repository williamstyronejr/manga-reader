// The one manga that is open: its chapters, on disk or on websites, and the pages
// of the chapter being read. As in library.h, the slow parts happen on background threads, and these
// functions are for the main thread and never wait for the disk.
#ifndef BOOK_H
#define BOOK_H

#include <stdbool.h>

#include "draw.h"
#include "store.h"

typedef struct {
    char *name;  // of its folder or file; "" for pages directly in the folder of the manga
    char *title; // to show
    char *path;  // NULL if it is not on disk, only on websites
    bool archive; // it is a ZIP file, not a folder
    double number, volume; // below 0: it has none
    int pages;     // on disk; -1 until counted. Otherwise as many as when it was last read,
                   // or 0
    Progress progress;

    // Where the pages are from or, if there are none yet, would be taken from.
    const Offer *offer;         // NULL: unknown
    const Offer *const *offers; // the choice there is, best first
    int offer_count;
} Chapter;

typedef enum { PAGE_UNLOADED, PAGE_LOADING, PAGE_LOADED, PAGE_BROKEN } PageState;

// A page is cut into parts from top to bottom, because tall strips can be larger
// than what a GPU takes in one piece.
enum { PART_ROWS = 1024 };

typedef struct {
    char *name;
    PageState state;
    bool online;       // it is from a website, because it is not on disk or cannot be read
    const char *error; // why it is broken; NULL: nobody knows
    bool again;        // for book.c: it has been loaded twice
    int width, height; // 0 until it has been loaded once; known from then on
    // Only while loaded. All parts are PART_ROWS high, except for the last.
    Image *parts;
    int part_count;
} Page;

typedef struct {
    char *title;
    bool listed; // everything up to `reading` is known
    Chapter *chapters;
    int chapter_count;
    StoredManga stored;   // sources, tags and more, from the database
    const char *language; // of the offers that are used
    int source;           // whose offers are preferred: position in the list, or -1

    int reading;       // chapter whose pages are below, or -1
    bool pages_listed; // the pages are known
    const Offer *online; // where the pages are from that are not from the disk, or NULL
    bool damaged;        // that is because the copy on disk, or some of it, cannot be read
    const char *error;   // why there are no pages; NULL: there are none to begin with
    Page *pages;
    int page_count;
} Book;

void book_open(const char *library_path, const char *title);
void book_close(void);
// Whether there is anything to read, on disk or online.
bool book_can_read(const Book *book, int chapter);
// -1: none, which frees the pages. What is not on disk, or cannot be read from there, comes
// from the website. That does not go to the library, see online.h.
void book_read(int chapter);
void book_retry(void); // tries once more to get what could not be loaded from there
void book_stop(void);        // before the program ends

// Takes in what the background threads have finished. The result is valid until
// the next call to any of these functions.
Book *book_update(void);
// Another number whenever pages are gone that were there. What has been drawn with their
// pictures must not be shown then, as it points to them.
int book_pages_serial(void);

// Remembers where the user is in the chapter being read, for good. See store.h.
void book_save(Progress progress, int64_t session);
void book_mark(int chapter, bool read);
// The chapter to go on with, or -1 if there is nothing left to read. It may not be
// on disk. `started` tells whether any of this manga was read before.
int book_next(const Book *book, bool *started);

// The user's choices, remembered for good. These change the list of chapters, so
// nothing may be open for reading.
void book_set_language(const char *code); // "": the one from the settings
void book_set_source(int source);         // position in the list
// Asks the database again, because the sources have something new. Shown once the
// chapter being read is closed.
void book_reload(void);
void book_renamed(void); // library_name may give something else for it now
// A chapter has come to be on disk. Nothing happens if it is not of this book.
void book_add_pages(const char *manga, const char *chapter, int pages, int64_t offer);
// It is not on disk any more, but may still be on websites.
void book_remove_pages(const char *manga, const char *chapter);
void book_choose(int chapter, const Offer *offer); // NULL: the best one
int64_t book_choice(int chapter); // the id of the offer chosen before, or 0

// Loads the pages from first to last, then up to this many before and after them, and
// drops pages further away. There is a limit to the memory that pages take: when they
// are large, it may be only one before and one after, but never less than that. Unless the
// user has switched the limit off: then all pages are loaded, the closest first.
void book_want(int first, int last, int before, int after);
void book_pictures_lost(void); // see AppDesc; book_want loads the pages again

#endif
