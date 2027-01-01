// Moves manga and chapters to the trash of the system, one after the other, on a
// background thread. Except where noted, these functions are for the main thread and never
// wait.
#ifndef REMOVE_H
#define REMOVE_H

#include <stdbool.h>

void remove_start(const char *library_path);
void remove_stop(void); // finishes what was asked for; it can still be taken

// Waits until no download is busy in there any more, so these have to be cancelled first.
void remove_add(const char *manga, const char *chapter); // NULL: all of this manga
// Whether it has been asked for, but not taken yet. A chapter also goes with its manga.
bool remove_is_going(const char *manga, const char *chapter);

typedef struct {
    char *manga, *chapter; // as they were given
    const char *error;     // why it is still there, or NULL
} Removal;
extern const char remove_not_there[]; // the error if it was gone already

// Comes after a call to plat_wake.
bool remove_take(Removal *removal); // free it with remove_free
void remove_free(Removal *removal);

#endif
