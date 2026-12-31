// By which names the manga in the library are known: those of their folders, those that the
// user has chosen, and all the titles that websites have for them. These functions are for the main thread and never
// wait for the disk.
#ifndef NAMES_H
#define NAMES_H

#include <stdbool.h>

// Asks the database, the first time this is called. Until it has answered, only the names
// of folders are known.
void names_want(void);
void names_changed(void); // the database has others now
void names_stop(void);

// Takes in what is new, in the library too. What the functions below return is valid until
// the next call of this or of library_update.
void names_update(void);
bool names_ready(void); // all of it is there

typedef struct {
    int manga;         // its position in the library
    const char *other; // the title with the words, or NULL if it is the one that is shown
} NameMatch;

// Manga with a name that has all of these words. Returns how many there are, which can be
// more than have room.
int names_search(const char *words, NameMatch *matches, int room);

// The folder that this address of a manga is linked to, or NULL. It may not be in the
// library any more.
const char *names_with_link(const char *url);

enum { MAX_SIMILAR = 3 };
typedef struct {
    const char *folders[MAX_SIMILAR];
    int count;
} Similar;

// Adds manga in the library with the same title, which ends with a 0 or a line break. They
// may be something else all the same. Those that this site has under another address are
// left out, because that is what they are for sure.
void names_add_similar(Similar *similar, const char *title, const char *site);

// A name for the folder of a new manga that no other one has, or NULL. malloc'ed.
char *names_new_folder(const char *title, const char *site);

#endif
