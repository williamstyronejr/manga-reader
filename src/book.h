// The one manga that is open: its chapters, and the pages of the chapter being
// read. As in library.h, the slow parts happen on background threads, and these
// functions are for the main thread and never wait for the disk.
#ifndef BOOK_H
#define BOOK_H

#include <stdbool.h>

#include "draw.h"
#include "store.h"

typedef struct {
    char *title;
    char *path;
    bool loose; // the pages are directly in the folder of the manga
    int pages;  // -1 until counted
    Progress progress; // once Book.progress_known
} Chapter;

typedef enum { PAGE_UNLOADED, PAGE_LOADING, PAGE_LOADED, PAGE_BROKEN } PageState;

// A page is cut into parts from top to bottom, because tall strips can be larger
// than what a GPU takes in one piece.
enum { PART_ROWS = 1024 };

typedef struct {
    char *name;
    PageState state;
    // Only while loaded. All parts are PART_ROWS high, except for the last.
    int width, height;
    Image *parts;
    int part_count;
} Page;

typedef struct {
    char *title;
    bool listed; // the chapters are known
    Chapter *chapters;
    int chapter_count;
    bool progress_known; // where the user is in each chapter; implies listed

    int reading;       // chapter whose pages are below, or -1
    bool pages_listed; // the pages are known
    Page *pages;
    int page_count;
} Book;

void book_open(const char *library_path, const char *title);
void book_close(void);
void book_read(int chapter); // -1: none, which frees the pages
void book_stop(void);        // before the program ends

// Takes in what the background threads have finished. The result is valid until
// the next call to any of these functions.
Book *book_update(void);

// Remembers where the user is in the chapter being read, for good. See store.h.
void book_save(Progress progress, int64_t session);
void book_mark(int chapter, bool read);
// The chapter to go on with, or -1 if there is nothing left to read. `started`
// tells whether any of this manga was read before.
int book_next(const Book *book, bool *started);

// Loads the pages from first to last, then this many before and after them, and
// drops pages further away.
void book_want(int first, int last, int before, int after);

#endif
