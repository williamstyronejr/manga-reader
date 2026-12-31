// The tags that websites have given to the manga in the library, and which manga have
// them. These functions are for the main thread and never wait for the disk.
#ifndef TAGS_H
#define TAGS_H

#include <stdbool.h>

typedef struct {
    const char *name;
    const int *manga; // positions in the library, in rising order
    int count;
} Tag;

// Asks the database, the first time this is called.
void tags_want(void);
void tags_changed(void); // the database has others now
void tags_stop(void);

// Takes in what is new, in the library too. What the functions below return is valid until
// the next call of this or of library_update.
void tags_update(void);
bool tags_ready(void); // the database has answered
const Tag *tags_list(int *count); // sorted by name
const Tag *tags_find(const char *name); // NULL if no manga has it

#endif
